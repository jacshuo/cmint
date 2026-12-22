#include "structure_internal.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <regex>
#include <set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace cmint {
using detail::require;
using detail::to_lower_copy;
using detail::upper_copy;

namespace structure_detail {

std::string identifier(std::string name) {
    std::replace(name.begin(), name.end(), '-', '_');
    return name;
}

std::string snake(const std::string& name) {
    std::string result;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto ch = static_cast<unsigned char>(name[i]);
        if (std::isupper(ch) && i &&
            (std::islower(static_cast<unsigned char>(name[i - 1])) ||
             (i + 1 < name.size() && std::islower(static_cast<unsigned char>(name[i + 1])))))
            result += '_';
        result += static_cast<char>(std::tolower(ch));
    }
    return result;
}

Json& find_entry(Json& entries, const std::string& key, const std::string& value) {
    for (auto& entry : entries)
        if (entry.at(key) == value) return entry;
    throw CmintError(ErrorCode::NotFound, "Not found: " + value);
}

const Json& target_ref(const Json& c, const std::string& name) {
    for (const auto& entry : c.at("targets"))
        if (entry.at("name") == name) return entry;
    throw CmintError(ErrorCode::NotFound, "Unknown target: " + name);
}

std::string prefix(const Json& t) {
    const auto root = t.at("root").get<std::string>();
    return root.empty() ? "" : root + "/";
}

std::string include_prefix(const Json& t) {
    if (t.contains("includePrefix")) return t.at("includePrefix");
    auto ns = t.at("namespace").get<std::string>();
    for (std::size_t pos = 0; (pos = ns.find("::", pos)) != std::string::npos;) ns.replace(pos, 2, "/");
    return ns;
}

std::string export_macro(const Json& t) {
    if (t.contains("exportMacro")) return t.at("exportMacro");
    auto name = include_prefix(t);
    std::replace(name.begin(), name.end(), '/', '_');
    return upper_copy(name) + "_EXPORT";
}

std::string kit_entry_stem(const std::string& kit_name) {
    const auto id = identifier(kit_name);
    return id.ends_with("_kit") ? id : id + "_kit";
}

std::string library_entry_stem(const std::string& target_name) {
    const auto id = identifier(target_name);
    if (id.ends_with("_lib") || id.ends_with("_library") || id.ends_with("_core"))
        return id;
    return id + "_lib";
}

std::string test_entry_stem(const std::string& test_name) {
    const auto id = identifier(test_name);
    if (id.ends_with("_test") || id.ends_with("_tests"))
        return id;
    return id + "_test";
}

bool is_class_owned_file(const Json& c, const std::string& path) {
    for (const auto& cls : c.at("classes")) {
        if (cls.at("header") == path || cls.at("source") == path) return true;
    }
    return false;
}

std::string rename_entry_leaf(const std::string& rel, const std::string& old_stem, const std::string& new_stem) {
    if (old_stem == new_stem || rel.find('/') != std::string::npos) return rel;
    const fs::path p(rel);
    if (p.stem().string() == old_stem) return new_stem + p.extension().string();
    return rel;
}

std::string file_base(const Json& t, const std::string& visibility, const std::string& kit) {
    auto base = prefix(t);
    base += visibility == "public"         ? "include/" + include_prefix(t) + "/"
            : t.at("kind") == "EXECUTABLE" ? "src/"
                                           : "src/internal/";
    if (!kit.empty()) base += kit + "/";
    return base;
}

std::string source_base(const Json& t, const std::string& visibility, const std::string& kit) {
    if (visibility == "internal") return file_base(t, visibility, kit);
    auto base = prefix(t) + "src/";
    if (!kit.empty()) base += kit + "/";
    return base;
}

std::string include_name(const Json& c, const Json& file) {
    const auto& t = target_ref(c, file.at("target"));
    const auto p = file.at("path").get<std::string>();
    const auto start = prefix(t) + "include/";
    if (p.starts_with(start)) return p.substr(start.size());
    const auto src = prefix(t) + "src/";
    if (p.starts_with(src)) return p.substr(src.size());
    return fs::path(p).filename().generic_string();
}

bool implementation(const std::string& path) {
    const auto ext = fs::path(path).extension().string();
    return ext == ".cpp" || ext == ".cc" || ext == ".cxx";
}

bool template_impl(const std::string& path) {
    const auto ext = fs::path(path).extension().string();
    return ext == ".tpp" || ext == ".inl" || ext == ".ipp";
}

bool header_like(const std::string& path) {
    const auto ext = fs::path(path).extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx" || template_impl(path);
}

ParsedDefine parse_define(const std::string& raw, bool allow_scope_prefix) {
    ParsedDefine parsed;
    std::string rest = trim(raw);
    require(!rest.empty(), "Empty compile macro entry");
    const auto eq_pos = rest.find('=');
    std::string head = eq_pos == std::string::npos ? rest : rest.substr(0, eq_pos);
    if (eq_pos != std::string::npos) {
        parsed.has_value = true;
        parsed.value = rest.substr(eq_pos + 1);
    }
    while (true) {
        const auto colon = head.find(':');
        if (colon == std::string::npos) break;
        const auto tok = head.substr(0, colon);
        const auto up = upper_copy(tok);
        if (allow_scope_prefix && parsed.scope.empty() &&
            (up == "PUBLIC" || up == "PRIVATE" || up == "INTERFACE")) {
            parsed.scope = up;
            head = head.substr(colon + 1);
            continue;
        }
        if (const auto plat = detail::normalize_platform_prefix(tok); !plat.empty() && parsed.platform.empty()) {
            parsed.platform = plat;
            head = head.substr(colon + 1);
            continue;
        }
        if (const auto cfg = detail::normalize_config_prefix(tok); !cfg.empty() && parsed.config.empty()) {
            parsed.config = cfg;
            head = head.substr(colon + 1);
            continue;
        }
        throw CmintError(
            ErrorCode::ValidationError,
            "Unsupported compile macro prefix '" + tok + "' in: " + raw +
                " (expected win/macos/linux/unix, debug/release/relwithdebinfo/minsizerel" +
                (allow_scope_prefix ? ", or PUBLIC/PRIVATE/INTERFACE" : "") + ")");
    }
    static const std::regex ident_re(R"([A-Za-z_][A-Za-z0-9_]*)");
    require(std::regex_match(head, ident_re), "Invalid target define: " + raw);
    parsed.name = head;
    if (parsed.has_value) {
        require(parsed.value.find(';') == std::string::npos &&
                    parsed.value.find('\r') == std::string::npos &&
                    parsed.value.find('\n') == std::string::npos &&
                    parsed.value.find("$<") == std::string::npos,
                "Invalid target define value (no ';', newlines, or '$<'): " + raw);
        if (!parsed.value.empty() && parsed.value.front() == '"') {
            require(parsed.value.size() >= 2 && parsed.value.back() == '"',
                    "Invalid target define (unterminated string literal): " + raw);
            const auto inner = parsed.value.substr(1, parsed.value.size() - 2);
            for (std::size_t i = 0; i < inner.size(); ++i) {
                if (inner[i] == '"' && detail::is_unescaped_quote(inner, i)) {
                    throw CmintError(ErrorCode::ValidationError,
                                     "Invalid target define (unescaped quote inside string literal): " + raw);
                }
            }
        } else {
            require(parsed.value.find('"') == std::string::npos,
                    "Invalid target define (wrap string values in quotes): " + raw);
        }
    }
    return parsed;
}

std::string normalize_template_params(std::string params) {
    params = trim(std::move(params));
    if (params.empty()) return "typename T";
    require(params.find('\n') == std::string::npos && params.find('\r') == std::string::npos &&
                params.find(';') == std::string::npos && params.find('{') == std::string::npos &&
                params.find('}') == std::string::npos,
            "Invalid template parameter list: " + params);
    int angle_depth = 0;
    int paren_depth = 0;
    for (char ch : params) {
        if (ch == '(') {
            ++paren_depth;
        } else if (ch == ')') {
            --paren_depth;
            require(paren_depth >= 0, "Invalid template parameter list (unbalanced parentheses): " + params);
        } else if (paren_depth == 0) {
            if (ch == '<') {
                ++angle_depth;
            } else if (ch == '>') {
                --angle_depth;
                require(angle_depth >= 0, "Invalid template parameter list (unbalanced '<>'): " + params);
            }
        }
    }
    require(paren_depth == 0 && angle_depth == 0, "Invalid template parameter list (unbalanced brackets): " + params);
    return params;
}

void add_file(Json& c, const std::string& path, const std::string& name,
              const std::string& visibility, const std::string& kit) {
    c["files"].push_back({{"path", path}, {"target", name}, {"visibility", visibility}, {"kit", kit}});
}

Json make_target(const std::string& name, const std::string& kind, const std::string& ns,
                 const std::string& root, Json links) {
    Json t{{"name", name}, {"kind", kind},   {"namespace", ns},
           {"root", root}, {"links", links}, {"linkScopes", Json::object()}};
    t["includePrefix"] = include_prefix(t);
    t["exportMacro"] = export_macro(t);
    return t;
}

void update_apps(Json& c) {
    c["apps"] = Json::array();
    for (const auto& t : c.at("targets"))
        if (t.at("kind") == "EXECUTABLE" && !t.value("test", false)) c["apps"].push_back(t.at("name"));
}

Json test_case(const std::string& name, const std::string& owner, const std::string& runner) {
    return {{"name", name}, {"target", owner}, {"type", runner.empty() ? "command" : "unit"},
            {"runner", runner}, {"enabled", true}, {"arguments", Json::array()}, {"timeout", 30}};
}

void initialize_tests(Json& c) {
    if (c.contains("testCases") || c.at("tests") == false) return;
    c["testCases"] = Json::array();
    if (c.at("layout") == "app") {
        for (const auto& app : c.at("apps"))
            c["testCases"].push_back(test_case(app.get<std::string>() + "_smoke", app));
    } else {
        const auto ns = c.at("namespace").get<std::string>();
        const auto core = std::find_if(c.at("targets").begin(), c.at("targets").end(),
            [&](const Json& t) { return detail::is_core_library(c, t); });
        if (core == c.at("targets").end()) {
            for (const auto& app : c.at("apps"))
                c["testCases"].push_back(test_case(app.get<std::string>() + "_smoke", app));
            return;
        }
        const auto owner = core->at("name").get<std::string>();
        auto runner = make_target(ns + "_tests", "EXECUTABLE", ns, "tests/smoke", Json::array({owner}));
        runner["test"] = true;
        c["targets"].push_back(runner);
        add_file(c, "tests/smoke" + source_extension(c), ns + "_tests");
        c["testCases"].push_back(test_case("smoke", owner, ns + "_tests"));
    }
}

std::vector<std::string> source_files(const fs::path& root, const Json& owner) {
    std::vector<std::string> result;
    for (const auto* folder : {"src", "include"}) {
        const auto directory = project_path(root, prefix(owner) + folder);
        std::error_code ec;
        if (!fs::exists(directory, ec) || ec) continue;
        fs::recursive_directory_iterator it(directory, ec), end;
        if (ec) continue;
        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                break;
            }
            const auto leaf = it->path().filename().string();
            bool redirect = it->is_symlink(ec);
            if (ec) {
                ec.clear();
                it.disable_recursion_pending();
                continue;
            }
#ifdef _WIN32
            const auto attributes = GetFileAttributesW(it->path().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                it.disable_recursion_pending();
                continue;
            }
            redirect = redirect || (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#endif
            if (redirect || leaf.starts_with('.') || leaf == "build" || leaf == "out" || leaf == "vcpkg_installed") {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || ec) {
                ec.clear();
                continue;
            }
            if (implementation(leaf) || header_like(leaf))
                result.push_back(it->path().lexically_relative(root).generic_string());
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace structure_detail

namespace {
void validate_namespace_segments(const std::string& ns, const char* label) {
    static const std::regex ns_re("[a-z][a-z0-9_]*(::[a-z][a-z0-9_]*)*");
    static const std::regex seg_re("[a-z][a-z0-9_]*");
    require(std::regex_match(ns, ns_re), std::string("Invalid ") + label + " namespace");
    for (const auto& segment : split(ns, ':')) {
        require(std::regex_match(segment, seg_re) && segment.find("__") == std::string::npos,
                "Namespace: use lowercase letters, digits and single underscores; start with a letter");
        require(!detail::cpp_keywords().contains(segment), "Namespace is a C++ keyword or reserved namespace");
        require(!detail::reserved_target_and_device_names().contains(segment), "Reserved project/namespace name");
    }
}

bool is_valid_option_condition(const std::string& cond) {
    return cond == "win" || cond == "windows" || cond == "macos" || cond == "darwin" ||
           cond == "linux" || cond == "unix" || cond == "msvc" || cond == "gcc" || cond == "clang";
}
} // namespace

std::string normalize_source_path(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    static const std::regex source_path_re(
        "[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*\\.(hpp|h|hh|hxx|tpp|inl|ipp|cpp|cc|cxx)");
    require(std::regex_match(path, source_path_re),
            "Source path/filename must use simple names and a C++ extension (paths are project-relative): " +
                path);
    const auto& reserved_devices = detail::reserved_device_names();
    for (const auto& part : fs::path(path)) {
        const auto value = to_lower_copy(part.stem().string());
        require(!reserved_devices.contains(value), "Reserved source path: " + path);
    }
    return path;
}

void initialize_structure(Json& c) {
    using namespace structure_detail;
    if (c.contains("targets")) {
        initialize_tests(c);
        return;
    }
    c["targets"] = Json::array();
    c["files"] = Json::array();
    c["kits"] = Json::array();
    c["classes"] = Json::array();
    const auto ns = c.at("namespace").get<std::string>();
    const auto layout = c.at("layout").get<std::string>();
    if (layout != "app") {
        const std::string core = "core";
        const auto core_root = layout == "workspace" ? std::string("libraries/core") : std::string("");
        const auto core_prefix = core_root.empty() ? std::string("") : core_root + "/";
        const auto core_stem = library_entry_stem(core);
        c["targets"].push_back(make_target(core, c.at("libraryType"), ns, core_root));
        add_file(c, core_prefix + "src/" + core_stem + source_extension(c), core, "public");
        add_file(c, core_prefix + "include/" + ns + "/" + core_stem + header_extension(c), core, "public");
        add_file(c, core_prefix + "src/internal/message" + header_extension(c), core, "internal");
    }
    const auto apps = c.at("apps");
    bool assigned_root_app = false;
    for (const auto& app : apps) {
        const auto name = app.get<std::string>();
        const bool use_empty_root = (layout == "app" && !assigned_root_app);
        if (use_empty_root) assigned_root_app = true;
        const auto root = use_empty_root ? std::string("") : "apps/" + name;
        auto links = Json::array();
        if (layout != "app") links.push_back("core");
        c["targets"].push_back(make_target(name, "EXECUTABLE", ns, root, links));
        add_file(c, (root.empty() ? "src/main" : root + "/src/main") + source_extension(c), name);
    }
    if (!c["targets"].empty()) {
        auto& first = c["targets"].at(0);
        const bool first_is_interface = first.at("kind") == "INTERFACE";
        for (const auto& dep : c.at("dependencies")) {
            for (const auto& imported : dep.at("targets")) {
                if (std::find(first["links"].begin(), first["links"].end(), imported) == first["links"].end())
                    first["links"].push_back(imported);
                if (!first_is_interface)
                    first["linkScopes"][imported.get<std::string>()] = dep.at("scope");
            }
        }
    }
    initialize_tests(c);
}

void reconcile_structure(Json& c) {
    using namespace structure_detail;
    if (!c.contains("targets")) return;
    const auto apps = c.at("apps").get<std::vector<std::string>>();
    auto& targets = c["targets"];
    std::set<std::string> removed;
    for (const auto& t : targets)
        if (t.at("kind") == "EXECUTABLE" && !t.value("test", false) &&
            std::find(apps.begin(), apps.end(), t.at("name").get<std::string>()) == apps.end())
            removed.insert(t.at("name"));
    for (const auto& test : c.value("testCases", Json::array()))
        require(!removed.contains(test.at("target")), "Target still has test " +
                test.at("name").get<std::string>() + "; remove or retarget the test first");
    for (const auto* collection : {"targets", "files", "kits", "classes"}) {
        auto& entries = c[collection];
        const auto key = std::string(collection) == "targets" ? "name" : "target";
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [&](const Json& entry) { return removed.contains(entry.at(key)); }),
                      entries.end());
    }
    for (const auto& name : apps) {
        const auto exists =
            std::any_of(targets.begin(), targets.end(), [&](const Json& t) { return t.at("name") == name; });
        if (!exists) {
            const auto ns = c.at("namespace").get<std::string>();
            auto links = Json::array();
            bool has_root_target = false;
            for (const auto& t : targets) {
                if (t.at("root") == "") has_root_target = true;
                if (detail::is_core_library(c, t)) links.push_back(t.at("name"));
            }
            const auto root = (c.at("layout") == "app" && !has_root_target) ? std::string("") : "apps/" + name;
            targets.push_back(make_target(name, "EXECUTABLE", ns, root, links));
            add_file(c, (root.empty() ? "src/main" : root + "/src/main") + source_extension(c), name);
        }
    }
    for (auto& t : targets)
        if (detail::is_core_library(c, t) && t.at("kind") != "INTERFACE")
            t["kind"] = c.at("libraryType");
    initialize_tests(c);
}

void validate_structure(const Json& c) {
    using namespace structure_detail;
    require(c.at("targets").is_array() && !c.at("targets").empty(), "Project needs at least one target");
    std::set<std::string> names, cmake_names, paths, kit_names, classes, roots, include_roots, export_names;
    static const std::regex name_re("[a-z][a-z0-9]*([_-][a-z0-9]+)*");
    static const std::regex slib_re(R"(((win|windows|macos|darwin|linux|unix|framework):)?[A-Za-z0-9_./+-]+)");
    static const std::regex angle_pch_re(R"(<[A-Za-z0-9_./+-]+>)");
    static const std::regex rel_pch_re(R"([A-Za-z0-9_./+-]+)");
    static const std::regex opt_body_re(R"([-/A-Za-z0-9_.,=+:]+)");
    static const std::regex test_root_re("tests/[a-z][a-z0-9_-]*");
    static const std::regex app_lib_root_re("(apps|libraries)/[a-z][a-z0-9_-]*");
    static const std::regex inc_prefix_re("[a-z][a-z0-9_]*(/[a-z][a-z0-9_]*)*");
    static const std::regex export_macro_re("[A-Z][A-Z0-9_]*");
    static const std::regex class_name_re("[A-Z][A-Za-z0-9]*");
    const auto& reserved = detail::reserved_target_and_device_names();

    for (const auto& t : c.at("targets")) {
        const auto n = t.at("name").get<std::string>();
        require(std::regex_match(n, name_re) && !reserved.contains(n) && names.insert(n).second,
                "Invalid or duplicate target: " + n);
        require(n != c.at("namespace").get<std::string>() + "_tests" || t.value("test", false),
                "Target name reserved for tests");
        require(t.at("kind") == "STATIC" || t.at("kind") == "SHARED" ||
                    t.at("kind") == "EXECUTABLE" || t.at("kind") == "INTERFACE",
                "Target kind must be STATIC, SHARED, INTERFACE or EXECUTABLE");
        if (t.contains("defines")) {
            require(t.at("defines").is_array(), "Target defines must be an array");
            std::set<std::string> def_keys;
            for (const auto& def : t.at("defines")) {
                require(def.is_string(), "Target define must be a string");
                const auto value = def.get<std::string>();
                const auto parsed = parse_define(value, false);
                require(def_keys.insert(parsed.key()).second, "Duplicate target define: " + value);
            }
        }
        if (t.contains("defineScopes")) {
            require(t.at("defineScopes").is_object(), "Target defineScopes must be an object");
            const auto defs = t.value("defines", Json::array());
            for (const auto& [def, scope] : t.at("defineScopes").items()) {
                require((scope == "PUBLIC" || scope == "PRIVATE" || scope == "INTERFACE") &&
                            std::find(defs.begin(), defs.end(), def) != defs.end(),
                        "Invalid define visibility entry: " + def);
            }
        }
        if (t.contains("systemLibs")) {
            require(t.at("systemLibs").is_array(), "Target systemLibs must be an array");
            std::set<std::string> slibs;
            for (const auto& lib : t.at("systemLibs")) {
                require(lib.is_string(), "Target system library must be a string");
                const auto value = lib.get<std::string>();
                require(std::regex_match(value, slib_re) && slibs.insert(value).second,
                        "Invalid or duplicate system library: " + value);
            }
        }
        if (t.contains("warningsAsErrors"))
            require(t.at("warningsAsErrors").is_boolean(), "Target warningsAsErrors must be a boolean");
        if (t.contains("unityBuild")) {
            require(t.at("unityBuild").is_boolean(), "Target unityBuild must be a boolean");
            require(!t.at("unityBuild").get<bool>() || t.at("kind") != "INTERFACE",
                    "INTERFACE target cannot enable unityBuild");
        }
        if (t.contains("gui")) {
            require(t.at("gui").is_boolean(), "Target gui must be a boolean");
            require(!t.at("gui").get<bool>() || t.at("kind") == "EXECUTABLE",
                    "Only EXECUTABLE targets can enable gui subsystem");
        }
        if (t.contains("exceptions")) {
            require(t.at("exceptions").is_boolean(), "Target exceptions must be a boolean");
            require(t.at("exceptions").get<bool>() || t.at("kind") != "INTERFACE",
                    "INTERFACE target cannot disable exceptions");
        }
        if (t.contains("rtti")) {
            require(t.at("rtti").is_boolean(), "Target rtti must be a boolean");
            require(t.at("rtti").get<bool>() || t.at("kind") != "INTERFACE",
                    "INTERFACE target cannot disable rtti");
        }
        if (t.contains("pch")) {
            require(t.at("pch").is_array(), "Target pch must be an array");
            require(t.at("pch").empty() || t.at("kind") != "INTERFACE",
                    "INTERFACE target cannot specify precompiled headers (pch)");
            std::set<std::string> pchs;
            for (const auto& hdr : t.at("pch")) {
                require(hdr.is_string(), "Target pch entry must be a string");
                const auto val = trim(hdr.get<std::string>());
                bool valid_pch = !val.empty();
                std::string dedup_key = val;
                if (valid_pch) {
                    if (val.starts_with('<') || val.ends_with('>')) {
                        valid_pch = std::regex_match(val, angle_pch_re) && val.find("..") == std::string::npos;
                    } else if (val.starts_with('"') || val.ends_with('"')) {
                        if (val.size() >= 3 && val.front() == '"' && val.back() == '"') {
                            const auto inner = detail::normalize_clean_relative_path(val.substr(1, val.size() - 2));
                            valid_pch = std::regex_match(inner, rel_pch_re) &&
                                        !detail::has_parent_traversal_or_unsafe_segments(inner);
                            dedup_key = inner;
                        } else {
                            valid_pch = false;
                        }
                    } else {
                        const auto clean = detail::normalize_clean_relative_path(val);
                        valid_pch = std::regex_match(clean, rel_pch_re) &&
                                    !detail::has_parent_traversal_or_unsafe_segments(clean);
                        dedup_key = clean;
                    }
                }
                require(valid_pch && pchs.insert(dedup_key).second,
                        "Invalid or duplicate target pch header: " + val);
            }
        }
        for (const auto* flag_key : {"compileOptions", "linkOptions"}) {
            if (!t.contains(flag_key)) continue;
            require(t.at(flag_key).is_array(), std::string("Target ") + flag_key + " must be an array");
            for (const auto& opt : t.at(flag_key)) {
                require(opt.is_string(), std::string("Target ") + flag_key + " entry must be a string");
                const auto val = opt.get<std::string>();
                bool valid_opt = !val.empty() && val.find('$') == std::string::npos;
                if (valid_opt) {
                    std::string body = val;
                    const auto colon = val.find(':');
                    if (colon != std::string::npos && val.front() != '-' && val.front() != '/') {
                        const auto cond = val.substr(0, colon);
                        body = val.substr(colon + 1);
                        valid_opt = is_valid_option_condition(cond) && !body.empty();
                    }
                    valid_opt = valid_opt && !body.empty() &&
                                (body.front() == '-' || body.front() == '/') &&
                                std::regex_match(body, opt_body_re);
                }
                require(valid_opt, std::string("Invalid target ") + flag_key + " entry: " + val);
            }
        }
        if (t.contains("assets")) {
            require(t.at("assets").is_array(), "Target assets must be an array");
            std::set<std::string> seen_assets;
            for (const auto& entry : t.at("assets")) {
                require(entry.is_string(), "Target asset entry must be a string");
                const auto raw = trim(entry.get<std::string>());
                require(!raw.empty() && raw.find(';') == std::string::npos &&
                            raw.find('\n') == std::string::npos && raw.find('\r') == std::string::npos &&
                            raw.find('"') == std::string::npos && raw.find('$') == std::string::npos,
                        "Invalid target asset entry: " + raw);
                // Detect Windows drive-letter paths (e.g. C:/foo) before splitting on ':' separator.
                if (detail::is_any_absolute_path(raw)) {
                    throw CmintError(ErrorCode::ValidationError,
                                     "Asset source path must be project-relative: " + raw);
                }
                const auto colon = raw.find(':');
                const auto src_part = colon == std::string::npos ? raw : raw.substr(0, colon);
                const auto dst_part = colon == std::string::npos ? std::string() : raw.substr(colon + 1);
                require(dst_part.find(':') == std::string::npos, "Invalid target asset entry: " + raw);
                const auto src_clean = detail::normalize_clean_relative_path(src_part);
                require(!src_clean.empty() && !detail::has_parent_traversal_or_unsafe_segments(src_clean),
                        "Asset source path must be project-relative: " + raw);
                std::string dedup_key = src_clean;
                if (colon != std::string::npos) {
                    const auto dst_clean = detail::normalize_clean_relative_path(dst_part);
                    require(!dst_clean.empty() && !detail::has_parent_traversal_or_unsafe_segments(dst_clean),
                            "Asset destination path must be relative: " + raw);
                    dedup_key = src_clean + ":" + dst_clean;
                }
                require(seen_assets.insert(dedup_key).second, "Duplicate target asset entry: " + raw);
            }
        }
        validate_namespace_segments(t.at("namespace").get<std::string>(), "target");
        const auto root = t.at("root").get<std::string>();
        require(root.empty() || std::regex_match(root, t.value("test", false) ? test_root_re : app_lib_root_re),
                "Invalid target root");
        require(!t.value("test", false) || (t.at("kind") == "EXECUTABLE" && root.starts_with("tests/")),
                "Test runners must be executable targets under tests/");
        require(roots.insert(root).second, "Targets must have distinct root directories");
        require(std::regex_match(include_prefix(t), inc_prefix_re), "Invalid public include prefix");
        require(std::regex_match(export_macro(t), export_macro_re), "Invalid export macro");
        if (t.at("kind") != "EXECUTABLE") {
            require(include_roots.insert(include_prefix(t)).second,
                    "Libraries must have distinct public include prefixes");
            require(export_names.insert(export_macro(t)).second, "Libraries must have distinct export macros");
            require(n != "core" || detail::is_core_library(c, t),
                    "Target name 'core' is reserved for the primary core library");
        }
        const auto cm_name = detail::cmake_target_name(c, t);
        require(cmake_names.insert(cm_name).second,
                "Physical CMake target name collision: " + cm_name + " (from target '" + n + "')");
    }

    Json apps = Json::array();
    bool primary_library = false;
    for (const auto& t : c.at("targets")) {
        if (t.at("kind") == "EXECUTABLE" && !t.value("test", false))
            apps.push_back(t.at("name"));
        else if (detail::is_core_library(c, t))
            primary_library = true;
    }
    auto expected_apps = c.at("apps").get<std::vector<std::string>>();
    auto actual_apps = apps.get<std::vector<std::string>>();
    std::sort(expected_apps.begin(), expected_apps.end());
    std::sort(actual_apps.begin(), actual_apps.end());
    require(expected_apps == actual_apps, "Executable list does not match the target registry");
    require(c.contains("testCases") || c.at("tests") == false || c.at("layout") == "app" ||
                primary_library,
            "The initial core smoke test requires the primary library");
    validate_vendors(c);

    std::set<std::string> visiting, visited;
    std::set<std::string> external;
    for (const auto& dep : c.at("dependencies")) {
        for (const auto& imported : dep.at("targets")) {
            const auto imported_name = imported.get<std::string>();
            if (names.contains(imported_name))
                throw CmintError(ErrorCode::Conflict,
                                 "Dependency imported target collides with project target: " + imported_name);
            external.insert(imported_name);
        }
    }
    for (const auto& v : c.value("vendors", Json::array()))
        external.insert(v.at("cmakeTarget").get<std::string>());

    std::function<void(const std::string&)> visit = [&](const std::string& n) {
        if (visited.contains(n)) return;
        require(visiting.insert(n).second, "Target dependency cycle: " + n);
        const auto& t = target_ref(c, n);
        const bool is_interface = t.at("kind") == "INTERFACE";
        for (const auto& [link, scope] : t.at("linkScopes").items()) {
            const bool valid_scope = is_interface
                ? (scope == "INTERFACE")
                : (scope == "PUBLIC" || scope == "PRIVATE");
            require(valid_scope &&
                        std::find(t.at("links").begin(), t.at("links").end(), link) != t.at("links").end(),
                    "Invalid link visibility entry: " + link);
        }
        std::set<std::string> links;
        for (const auto& link : t.at("links")) {
            require(links.insert(link).second, "Links must be distinct library targets");
            if (external.contains(link)) continue;
            require(target_ref(c, link).at("kind") != "EXECUTABLE", "Only library targets can be linked");
            visit(link);
        }
        visiting.erase(n);
        visited.insert(n);
    };
    for (const auto& n : names) visit(n);

    std::set<std::string> test_names, runners;
    require(!c.contains("testCases") || c.at("testCases").is_array(), "Test registry must be an array");
    for (const auto& test : c.value("testCases", Json::array())) {
        const auto n = test.at("name").get<std::string>();
        require(std::regex_match(n, name_re) && !reserved.contains(n) && test_names.insert(n).second,
                "Invalid or duplicate test: " + n);
        const auto& subject = target_ref(c, test.at("target"));
        require(!subject.value("test", false), "A test cannot test another test runner");
        require(test.at("enabled").is_boolean(), "Test enabled must be boolean");
        require(test.at("timeout").is_number_integer() && test.at("timeout").get<int>() >= 1 &&
                    test.at("timeout").get<int>() <= 86400,
                "Test timeout must be 1..86400 seconds");
        require(test.at("arguments").is_array(), "Test arguments must be a JSON string array");
        for (const auto& argument : test.at("arguments"))
            require(argument.is_string() && argument.get<std::string>().find('\0') == std::string::npos &&
                        argument.get<std::string>().find("$<") == std::string::npos,
                    "Test arguments must be strings without NUL or CMake generator expressions");
        if (test.at("type") == "unit") {
            const auto& runner = target_ref(c, test.at("runner"));
            require(runner.value("test", false) && runners.insert(test.at("runner")).second,
                    "Each unit test needs its own test runner");
            if (subject.at("kind") != "EXECUTABLE")
                require(std::find(runner.at("links").begin(), runner.at("links").end(), subject.at("name")) !=
                            runner.at("links").end(),
                        "Test runner must link its tested library");
        } else {
            require(test.at("type") == "command" && test.at("runner") == "" &&
                        subject.at("kind") == "EXECUTABLE",
                    "Command tests require an executable target");
        }
    }
    for (const auto& t : c.at("targets"))
        require(!t.value("test", false) || runners.contains(t.at("name")), "Orphan test runner");

    for (const auto& kit : c.at("kits")) {
        const auto n = kit.at("name").get<std::string>();
        require(std::regex_match(n, name_re) && !reserved.contains(n) && kit_names.insert(n).second,
                "Invalid or duplicate kit: " + n);
        const auto& kit_owner = target_ref(c, kit.at("target"));
        require(kit.at("visibility") == "public" || kit.at("visibility") == "internal",
                "Invalid kit visibility");
        require(kit.at("visibility") != "public" || kit_owner.at("kind") != "EXECUTABLE",
                "Executable kits must be internal");
        require(kit.at("visibility") != "internal" || kit_owner.at("kind") != "INTERFACE",
                "INTERFACE library classes/kits must be public");
        if (kit.contains("template"))
            require(kit.at("template").is_boolean(), "Kit template flag must be boolean");
        validate_namespace_segments(kit.at("namespace").get<std::string>(), "kit");
        if (kit.contains("packages")) {
            require(kit.at("packages").is_array(), "Kit packages must be an array");
            std::set<std::string> kit_pkgs;
            for (const auto& pkg : kit.at("packages")) {
                require(pkg.is_string(), "Kit package entry must be a string");
                const auto port = pkg.get<std::string>();
                require(kit_pkgs.insert(port).second, "Duplicate kit package dependency: " + port);
                const auto dep = std::find_if(c.at("dependencies").begin(), c.at("dependencies").end(),
                                              [&](const Json& d) { return d.at("port") == port; });
                require(dep != c.at("dependencies").end(), "Kit refers to unknown dependency: " + port);
                for (const auto& imported : dep->at("targets"))
                    require(std::find(kit_owner.at("links").begin(), kit_owner.at("links").end(), imported) !=
                                kit_owner.at("links").end(),
                            "Kit package dependency requires target " + kit_owner.at("name").get<std::string>() +
                                " to link " + imported.get<std::string>());
            }
        }
        if (kit.contains("vendors")) {
            require(kit.at("vendors").is_array(), "Kit vendors must be an array");
            std::set<std::string> kit_vendors;
            const auto all_vendors = c.value("vendors", Json::array());
            for (const auto& vitem : kit.at("vendors")) {
                require(vitem.is_string(), "Kit vendor entry must be a string");
                const auto vname = vitem.get<std::string>();
                require(kit_vendors.insert(vname).second, "Duplicate kit vendor dependency: " + vname);
                const auto found = std::find_if(all_vendors.begin(), all_vendors.end(),
                                                [&](const Json& v) { return v.at("name") == vname; });
                require(found != all_vendors.end(), "Kit refers to unknown vendor: " + vname);
                const auto ctarget = found->at("cmakeTarget").get<std::string>();
                require(std::find(kit_owner.at("links").begin(), kit_owner.at("links").end(), ctarget) !=
                            kit_owner.at("links").end(),
                        "Kit vendor dependency requires target " + kit_owner.at("name").get<std::string>() +
                            " to link " + ctarget);
            }
        }
    }

    visiting.clear();
    visited.clear();
    std::function<void(const std::string&)> visit_kit = [&](const std::string& n) {
        if (visited.contains(n)) return;
        require(visiting.insert(n).second, "Kit dependency cycle: " + n);
        const auto it = std::find_if(c.at("kits").begin(), c.at("kits").end(),
                                     [&](const Json& k) { return k.at("name") == n; });
        require(it != c.at("kits").end(), "Unknown kit dependency: " + n);
        std::set<std::string> dependencies;
        for (const auto& dependency : it->at("depends")) {
            require(dependencies.insert(dependency).second, "Duplicate kit dependency");
            const auto other = std::find_if(c.at("kits").begin(), c.at("kits").end(),
                                            [&](const Json& k) { return k.at("name") == dependency; });
            require(other != c.at("kits").end(), "Unknown kit dependency: " + dependency.get<std::string>());
            if (other->at("target") != it->at("target")) {
                require(other->at("visibility") == "public", "Internal kit cannot be used from another target");
                const auto& links = target_ref(c, it->at("target")).at("links");
                require(std::find(links.begin(), links.end(), other->at("target")) != links.end(),
                        "Kit dependency requires a link to target " + other->at("target").get<std::string>());
            }
            visit_kit(dependency);
        }
        visiting.erase(n);
        visited.insert(n);
    };
    for (const auto& n : kit_names) visit_kit(n);

    std::map<std::string, int> implementations;
    std::map<std::string, std::string> seen_guards;
    const bool use_traditional_guard = header_guard(c) == "guard";
    const auto hdr_ext = header_extension(c);

    for (const auto& f : c.at("files")) {
        const auto path = normalize_source_path(f.at("path"));
        const auto key = to_lower_copy(path);
        require(paths.insert(key).second, "Duplicate file (case-insensitive): " + path);
        const auto& t = target_ref(c, f.at("target"));
        require(f.at("visibility") == "public" || f.at("visibility") == "internal", "Invalid file visibility");
        const auto kit = f.at("kit").get<std::string>();
        const auto vis = f.at("visibility").get<std::string>();
        if (!kit.empty()) {
            const auto found = std::find_if(c.at("kits").begin(), c.at("kits").end(), [&](const Json& entry) {
                return entry.at("name") == kit && entry.at("target") == f.at("target") &&
                       entry.at("visibility") == vis;
            });
            require(found != c.at("kits").end(), "File refers to an unknown or incompatible kit");
            if (vis == "internal") {
                require(path.starts_with(file_base(t, "internal", kit)),
                        "Internal kit headers and sources must be co-located inside their kit directory: " + path);
            } else {
                const auto expected_base = implementation(path)
                    ? source_base(t, "public", kit)
                    : file_base(t, "public", kit);
                require(path.starts_with(expected_base),
                        "Public kit files must stay inside their kit directories: " + path);
            }
        }
        const auto p = prefix(t);
        const bool is_smoke_runner_file =
            t.value("test", false) && t.at("root") == "tests/smoke" && fs::path(path).parent_path() == "tests";
        require(path.starts_with(p + "src/") || path.starts_with(p + "include/") || is_smoke_runner_file,
                "File must be inside its target's src/include directory: " + path);
        require(!implementation(path) || !path.starts_with(p + "include/"),
                "Implementation files cannot be inside include directory: " + path);
        if (t.at("kind") != "EXECUTABLE") {
            const auto gen_version = p + "include/" + include_prefix(t) + "/version" + hdr_ext;
            require(key != to_lower_copy(gen_version),
                    "Header collides with generated version header: " + path);
            if (t.at("kind") != "INTERFACE") {
                const auto gen_export = p + "include/" + include_prefix(t) + "/export" + hdr_ext;
                require(key != to_lower_copy(gen_export),
                        "Header collides with generated export header: " + path);
            }
            if (kit.empty() && !is_smoke_runner_file) {
                if (vis == "internal") {
                    require(path.starts_with(p + "src/internal/"),
                            "Library internal files must be inside " + p + "src/internal/: " + path);
                } else if (implementation(path)) {
                    require(path.starts_with(p + "src/") && !path.starts_with(p + "src/internal/"),
                            "Public library implementation files must be inside " + p + "src/ (outside src/internal/): " + path);
                }
            }
        }
        if (vis == "public") {
            require(t.at("kind") != "EXECUTABLE", "Executable files cannot be public");
            if (!implementation(path))
                require(path.starts_with(p + "include/"),
                        "Public headers must be in their target's include directory");
        }
        if (t.at("kind") == "INTERFACE") {
            require(!implementation(path), "INTERFACE library targets must be header-only: " + path);
            require(f.at("visibility") == "public", "INTERFACE library files must be public: " + path);
        }
        if (use_traditional_guard && header_like(path)) {
            const auto guard = source_guard(path);
            const auto [it, inserted] = seen_guards.emplace(guard, path);
            require(inserted,
                    "Header include guard '" + guard + "' collides between '" + it->second + "' and '" + path + "'");
        }
        if (implementation(path)) ++implementations[f.at("target")];
    }

    for (const auto& n : names) {
        if (target_ref(c, n).at("kind") == "INTERFACE") continue;
        require(implementations[n] > 0, "Target needs at least one .cpp/.cc/.cxx: " + n);
    }

    for (const auto& cls : c.at("classes")) {
        const auto n = cls.at("name").get<std::string>();
        require(std::regex_match(n, class_name_re) && classes.insert(n).second,
                "Class names must be unique PascalCase identifiers: " + n);
        for (const auto* field : {"header", "source"}) {
            const auto p = cls.at(field).get<std::string>();
            if (p.empty()) {
                require(std::string(field) == "source" && cls.at("template") == true, "Missing class file");
                continue;
            }
            if (std::string(field) == "source" && cls.at("template") == true)
                require(template_impl(p), "Template class split source must use .tpp/.inl/.ipp: " + p);
            require(std::any_of(c.at("files").begin(), c.at("files").end(),
                                [&](const Json& f) {
                                    return f.at("path") == p && f.at("target") == cls.at("target") &&
                                           f.at("kit") == cls.at("kit");
                                }),
                    "Class file is not registered: " + p);
        }
    }
}

} // namespace cmint
