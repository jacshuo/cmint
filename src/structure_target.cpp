#include "structure_internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <iostream>
#include <regex>
#include <set>

namespace cmint::structure_detail {
using detail::require;
using detail::to_lower_copy;

namespace {

void manage_defines_interactive(Json& t) {
    const bool header_only = t.at("kind") == "INTERFACE";
    static const std::regex macro_ident_re(R"([A-Za-z_][A-Za-z0-9_]*)");
    for (;;) {
        auto defs = t.value("defines", Json::array());
        auto scopes = t.value("defineScopes", Json::object());
        std::cout << '\n' << terminal::color(terminal::heading) << "Compile macros for "
                  << t.at("name").get<std::string>() << " (" << defs.size() << ")"
                  << terminal::color(terminal::reset) << '\n';
        if (defs.empty()) {
            std::cout << "  (none)\n";
        } else {
            for (std::size_t i = 0; i < defs.size(); ++i) {
                const auto val = defs[i].get<std::string>();
                const auto sc = header_only ? std::string("INTERFACE") : scopes.value(val, "PRIVATE");
                std::cout << "  " << (i + 1) << "  [" << sc << "] " << val << '\n';
            }
        }
        std::vector<std::string> actions{"done", "add"};
        std::map<std::string, std::string> details{
            {"done", "Finish macro editing"},
            {"add", "Add or update a macro (supports win:/macos:/linux:/unix:, debug:/release:, string values)"}};
        if (!defs.empty()) {
            actions.push_back("remove");
            details["remove"] = "Remove an existing macro";
            if (!header_only) {
                actions.push_back("scope");
                details["scope"] = "Change visibility (PRIVATE/PUBLIC) of one macro without changing its value";
            }
        }
        const auto act = input_value("Macro action", "done", actions, {}, false, std::nullopt, false, details);
        if (act == "done") break;
        if (act == "add") {
            const auto mname = input_value("Macro name (e.g. FOO or ENABLE_LOG)", "", {},
                                           [](const std::string& v) {
                                               require(std::regex_match(v, macro_ident_re),
                                                       "Macro name must be a valid identifier (A-Z, a-z, 0-9, _)");
                                           });
            const auto mval = input_value(
                "Macro value (optional; wrap strings in quotes like \"dev\")", "", {},
                [](const std::string& v) {
                    if (!v.empty()) (void)parse_define("CMINT_PROBE=" + v, false);
                });
            const auto plat = input_value("Platform condition", "none",
                                          {"none", "win", "macos", "linux", "unix"});
            const auto cfg = input_value("Build configuration condition", "none",
                                         {"none", "debug", "release", "relwithdebinfo", "minsizerel"});
            const auto scope = header_only
                ? std::string("INTERFACE")
                : input_value("Macro visibility", "PRIVATE", {"PRIVATE", "PUBLIC"});
            std::string expr;
            if (plat != "none") expr += plat + ":";
            if (cfg != "none") expr += cfg + ":";
            expr += mname;
            if (!mval.empty()) expr += "=" + mval;
            const auto parsed = parse_define(expr, false);
            const auto canonical = parsed.canonical();
            const auto key = parsed.key();
            bool replaced = false;
            for (auto& existing : defs) {
                const auto old_val = existing.get<std::string>();
                if (parse_define(old_val, false).key() == key) {
                    scopes.erase(old_val);
                    existing = canonical;
                    scopes[canonical] = scope;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                defs.push_back(canonical);
                scopes[canonical] = scope;
            }
            t["defines"] = defs;
            t["defineScopes"] = scopes;
        } else if (act == "remove") {
            std::vector<std::string> items;
            for (const auto& d : defs) items.push_back(d.get<std::string>());
            const auto picked = pick(items, "Select macro to remove");
            defs.erase(std::remove(defs.begin(), defs.end(), picked), defs.end());
            scopes.erase(picked);
            if (defs.empty()) {
                t.erase("defines");
                t.erase("defineScopes");
            } else {
                t["defines"] = defs;
                t["defineScopes"] = scopes;
            }
        } else if (act == "scope") {
            std::vector<std::string> items;
            for (const auto& d : defs) items.push_back(d.get<std::string>());
            const auto picked = pick(items, "Select macro to change visibility");
            const auto cur = scopes.value(picked, "PRIVATE");
            const auto next_scope = input_value("Visibility for " + picked, cur, {"PRIVATE", "PUBLIC"});
            scopes[picked] = next_scope;
            t["defineScopes"] = scopes;
        }
    }
}

std::pair<bool, std::string> peel_unconditioned_selector(const std::string& raw_sel) {
    const auto trimmed = trim(raw_sel);
    if (to_lower_copy(trimmed).starts_with("none:")) {
        return {true, trimmed.substr(5)};
    }
    return {false, trimmed};
}

void apply_target_flags(Json& t, const Json& opts) {
    const bool header_only = t.at("kind") == "INTERFACE";
    if (opts.contains("defines")) {
        const auto raw = opts.at("defines").get<std::string>();
        if (raw == "-") {
            t.erase("defines");
            t.erase("defineScopes");
        } else {
            const auto entries = detail::split_csv_quoted(raw);
            Json list = Json::array();
            auto scopes = t.value("defineScopes", Json::object());
            const auto fallback_scope = header_only ? std::string("INTERFACE")
                                                    : opts.value("scope", std::string("PRIVATE"));
            auto next_scopes = Json::object();
            for (const auto& entry : entries) {
                const auto parsed = parse_define(entry, true);
                const auto canonical = parsed.canonical();
                list.push_back(canonical);
                if (header_only) {
                    next_scopes[canonical] = "INTERFACE";
                } else if (!parsed.scope.empty()) {
                    require(parsed.scope == "PUBLIC" || parsed.scope == "PRIVATE",
                            "Non-INTERFACE target define scope must be PUBLIC or PRIVATE: " + entry);
                    next_scopes[canonical] = parsed.scope;
                } else {
                    next_scopes[canonical] = opts.contains("scope") ? fallback_scope
                                                                    : scopes.value(canonical, fallback_scope);
                }
            }
            t["defines"] = list;
            t["defineScopes"] = next_scopes;
        }
    }
    if (opts.contains("removeDefine")) {
        auto defs = t.value("defines", Json::array());
        auto scopes = t.value("defineScopes", Json::object());
        for (const auto& entry : detail::split_csv_quoted(opts.at("removeDefine").get<std::string>())) {
            const auto [only_unconditioned, clean_entry] = peel_unconditioned_selector(entry);
            const auto parsed_entry = parse_define(clean_entry, false);
            require(!only_unconditioned || (parsed_entry.platform.empty() && parsed_entry.config.empty()),
                    "Cannot combine 'none:' with platform/config prefixes: " + entry);
            const bool has_cond = !parsed_entry.platform.empty() || !parsed_entry.config.empty();
            bool removed_any = false;
            for (auto it = defs.begin(); it != defs.end();) {
                const auto val = it->get<std::string>();
                const auto existing = parse_define(val, false);
                const bool matches = val == entry ||
                    (only_unconditioned
                         ? (existing.platform.empty() && existing.config.empty() &&
                            existing.name == parsed_entry.name)
                         : (has_cond ? existing.key() == parsed_entry.key()
                                     : existing.name == parsed_entry.name));
                if (matches) {
                    scopes.erase(val);
                    it = defs.erase(it);
                    removed_any = true;
                } else {
                    ++it;
                }
            }
            require(removed_any,
                    "Define not found on target " + t.at("name").get<std::string>() + ": " + entry,
                    ErrorCode::NotFound);
        }
        if (defs.empty()) {
            t.erase("defines");
            t.erase("defineScopes");
        } else {
            t["defines"] = defs;
            t["defineScopes"] = scopes;
        }
    }
    if (opts.contains("addDefine")) {
        auto defs = t.value("defines", Json::array());
        auto scopes = t.value("defineScopes", Json::object());
        const auto default_scope = header_only ? std::string("INTERFACE")
                                               : opts.value("scope", std::string("PRIVATE"));
        for (const auto& entry : detail::split_csv_quoted(opts.at("addDefine").get<std::string>())) {
            const auto parsed = parse_define(entry, true);
            const auto canonical = parsed.canonical();
            const auto key = parsed.key();
            std::string chosen_scope = header_only ? std::string("INTERFACE") : default_scope;
            bool has_explicit_scope = !parsed.scope.empty() || opts.contains("scope");
            if (!header_only && !parsed.scope.empty()) {
                require(parsed.scope == "PUBLIC" || parsed.scope == "PRIVATE",
                        "Non-INTERFACE target define scope must be PUBLIC or PRIVATE: " + entry);
                chosen_scope = parsed.scope;
            }
            bool replaced = false;
            for (auto& existing : defs) {
                const auto old_val = existing.get<std::string>();
                if (parse_define(old_val, false).key() == key) {
                    if (!has_explicit_scope && scopes.contains(old_val))
                        chosen_scope = scopes.at(old_val).get<std::string>();
                    scopes.erase(old_val);
                    existing = canonical;
                    scopes[canonical] = header_only ? "INTERFACE" : chosen_scope;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                defs.push_back(canonical);
                scopes[canonical] = header_only ? "INTERFACE" : chosen_scope;
            }
        }
        t["defines"] = defs;
        t["defineScopes"] = scopes;
    }
    if (opts.contains("defineScope")) {
        auto defs = t.value("defines", Json::array());
        auto scopes = t.value("defineScopes", Json::object());
        for (const auto& spec : detail::split_csv_quoted(opts.at("defineScope").get<std::string>())) {
            const auto eq = spec.rfind('=');
            require(eq != std::string::npos && eq > 0 && eq + 1 < spec.size(),
                    "Expected KEY=PUBLIC|PRIVATE|INTERFACE for --define-scope: " + spec);
            const auto key_raw = trim(spec.substr(0, eq));
            const auto scope_val = detail::upper_copy(trim(spec.substr(eq + 1)));
            require(scope_val == "PUBLIC" || scope_val == "PRIVATE" || scope_val == "INTERFACE",
                    "Define visibility must be PUBLIC, PRIVATE or INTERFACE: " + spec);
            if (header_only)
                require(scope_val == "INTERFACE", "INTERFACE target defines must have INTERFACE visibility");
            else
                require(scope_val == "PUBLIC" || scope_val == "PRIVATE",
                        "Non-INTERFACE target define visibility must be PUBLIC or PRIVATE: " + spec);
            const auto [only_unconditioned, clean_key] = peel_unconditioned_selector(key_raw);
            const auto parsed_key = parse_define(clean_key, false);
            require(!only_unconditioned || (parsed_key.platform.empty() && parsed_key.config.empty()),
                    "Cannot combine 'none:' with platform/config prefixes: " + spec);
            const bool has_cond = !parsed_key.platform.empty() || !parsed_key.config.empty();
            bool updated = false;
            for (const auto& existing : defs) {
                const auto val = existing.get<std::string>();
                const auto p = parse_define(val, false);
                const bool matches = only_unconditioned
                    ? (p.platform.empty() && p.config.empty() && p.name == parsed_key.name)
                    : (has_cond ? (p.key() == parsed_key.key()) : (p.name == parsed_key.name));
                if (matches) {
                    scopes[val] = scope_val;
                    updated = true;
                }
            }
            require(updated,
                    "Define not found on target " + t.at("name").get<std::string>() + ": " + key_raw,
                    ErrorCode::NotFound);
        }
        t["defineScopes"] = scopes;
    }
    if (opts.contains("systemLibs")) {
        const auto raw = opts.at("systemLibs").get<std::string>();
        if (raw == "-") t.erase("systemLibs");
        else t["systemLibs"] = split(raw, ',');
    }
    if (opts.contains("warningsAsErrors")) {
        t["warningsAsErrors"] = opts.at("warningsAsErrors") == "true";
    }
    if (opts.contains("pch")) {
        const auto raw = opts.at("pch").get<std::string>();
        if (raw == "-") t.erase("pch");
        else t["pch"] = detail::split_csv_quoted(raw);
    }
    if (opts.contains("unityBuild")) {
        const bool enabled = opts.at("unityBuild") == "true";
        if (enabled) t["unityBuild"] = true;
        else t.erase("unityBuild");
    }
    if (opts.contains("gui")) {
        const bool enabled = opts.at("gui") == "true";
        if (enabled) t["gui"] = true;
        else t.erase("gui");
    }
    if (opts.contains("exceptions")) {
        const bool enabled = opts.at("exceptions") == "true";
        if (!enabled) t["exceptions"] = false;
        else t.erase("exceptions");
    }
    if (opts.contains("rtti")) {
        const bool enabled = opts.at("rtti") == "true";
        if (!enabled) t["rtti"] = false;
        else t.erase("rtti");
    }
    if (opts.contains("compileOptions")) {
        const auto raw = opts.at("compileOptions").get<std::string>();
        if (raw == "-") t.erase("compileOptions");
        else t["compileOptions"] = split_option_list(raw);
    }
    if (opts.contains("linkOptions")) {
        const auto raw = opts.at("linkOptions").get<std::string>();
        if (raw == "-") t.erase("linkOptions");
        else t["linkOptions"] = split_option_list(raw);
    }
    if (opts.contains("assets")) {
        const auto raw = opts.at("assets").get<std::string>();
        if (raw == "-") t.erase("assets");
        else t["assets"] = split(raw, ',');
    }
    if (opts.contains("removeAsset")) {
        auto assets = t.value("assets", Json::array());
        for (const auto& entry : split(opts.at("removeAsset").get<std::string>(), ',')) {
            const auto clean_entry = detail::normalize_clean_relative_path(entry);
            bool removed_any = false;
            for (auto it = assets.begin(); it != assets.end();) {
                const auto val = it->get<std::string>();
                const auto colon = val.find(':');
                const auto src = detail::normalize_clean_relative_path(
                    colon == std::string::npos ? val : val.substr(0, colon));
                if (val == entry || src == clean_entry) {
                    it = assets.erase(it);
                    removed_any = true;
                } else {
                    ++it;
                }
            }
            require(removed_any,
                    "Asset not found on target " + t.at("name").get<std::string>() + ": " + entry,
                    ErrorCode::NotFound);
        }
        if (assets.empty()) t.erase("assets");
        else t["assets"] = assets;
    }
    if (opts.contains("addAsset")) {
        auto assets = t.value("assets", Json::array());
        for (const auto& entry : split(opts.at("addAsset").get<std::string>(), ',')) {
            const auto colon = entry.find(':');
            const auto key = detail::normalize_clean_relative_path(
                colon == std::string::npos ? entry : entry.substr(0, colon));
            bool replaced = false;
            for (auto& existing : assets) {
                const auto val = existing.get<std::string>();
                const auto cpos = val.find(':');
                const auto esrc = detail::normalize_clean_relative_path(
                    cpos == std::string::npos ? val : val.substr(0, cpos));
                if (!key.empty() && esrc == key) {
                    existing = entry;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) assets.push_back(entry);
        }
        t["assets"] = assets;
    }
}

void manage_advanced_target_options_interactive(Json& t) {
    const bool header_only = t.at("kind") == "INTERFACE";
    const bool is_exe = t.at("kind") == "EXECUTABLE";
    if (!header_only) {
        const auto cur_pch = joined(t.value("pch", Json::array()));
        const auto next_pch = prompt("Precompiled headers (comma-separated, e.g. <vector>,<string>; '-' clears)",
                                     cur_pch);
        if (next_pch == "-" || next_pch.empty()) t.erase("pch");
        else t["pch"] = detail::split_csv_quoted(next_pch);
        if (confirm("Enable Unity Build (faster compilation)", t.value("unityBuild", false),
                    "Combines multiple .cxx files into fewer translation units to speed up builds, but may expose colliding macros or anonymous-namespace symbols."))
            t["unityBuild"] = true;
        else
            t.erase("unityBuild");
        if (is_exe) {
            if (confirm("Windows GUI subsystem (hide console window)", t.value("gui", false),
                        "Sets WIN32_EXECUTABLE ON so launching the app on Windows does not pop up a console window (ignored on macOS/Linux)."))
                t["gui"] = true;
            else
                t.erase("gui");
        }
        if (!confirm("Enable C++ exceptions", t.value("exceptions", true),
                     "Disabling emits -fno-exceptions / /EHs-c- and defines _HAS_EXCEPTIONS=0; try/catch/throw will fail to compile."))
            t["exceptions"] = false;
        else
            t.erase("exceptions");
        if (!confirm("Enable C++ RTTI", t.value("rtti", true),
                     "Disabling emits -fno-rtti / /GR-; dynamic_cast and typeid will stop working for this target."))
            t["rtti"] = false;
        else
            t.erase("rtti");
    }
    const auto cur_copts = joined_options(t.value("compileOptions", Json::array()));
    const auto next_copts = prompt("Extra compile options (supports win:/macos:/linux:/msvc:/gcc:/clang:; '-' clears)",
                                   cur_copts);
    if (next_copts == "-" || next_copts.empty()) t.erase("compileOptions");
    else t["compileOptions"] = split_option_list(next_copts);
    const auto cur_lopts = joined_options(t.value("linkOptions", Json::array()));
    const auto next_lopts = prompt("Extra link options (supports win:/macos:/linux:/msvc:/gcc:/clang:; '-' clears)",
                                   cur_lopts);
    if (next_lopts == "-" || next_lopts.empty()) t.erase("linkOptions");
    else t["linkOptions"] = split_option_list(next_lopts);
    const auto cur_assets = joined(t.value("assets", Json::array()));
    const auto next_assets = prompt("Runtime assets to copy/install (e.g. assets,configs/app.json:configs/app.json; '-' clears)",
                                    cur_assets);
    if (next_assets == "-" || next_assets.empty()) t.erase("assets");
    else t["assets"] = split(next_assets, ',');
}

void apply_incremental_links(Json& c, Json& t, const std::string& name, bool library, const Json& opts, bool yes) {
    if (opts.contains("addLink") || opts.contains("removeLink")) {
        if (opts.contains("removeLink")) {
            auto& links = t["links"];
            for (const auto& entry : split(opts.at("removeLink").get<std::string>(), ',')) {
                const auto it = std::find(links.begin(), links.end(), entry);
                require(it != links.end(),
                        "Link not found on target " + name + ": " + entry,
                        ErrorCode::NotFound);
                links.erase(it);
                if (t.contains("linkScopes") && t["linkScopes"].is_object())
                    t["linkScopes"].erase(entry);
            }
        }
        if (opts.contains("addLink")) {
            const auto valid_links = valid_link_targets_for(c, name);
            const bool is_iface = t.at("kind") == "INTERFACE";
            const std::string link_scope = is_iface ? std::string("INTERFACE")
                : (opts.contains("scope") ? opts.at("scope").get<std::string>()
                                          : (library ? std::string("PUBLIC") : std::string("PRIVATE")));
            auto& links = t["links"];
            for (const auto& entry : split(opts.at("addLink").get<std::string>(), ',')) {
                require(valid_links.contains(entry),
                        "Unknown or non-linkable target for " + name + ": " + entry);
                if (std::find(links.begin(), links.end(), entry) == links.end())
                    links.push_back(entry);
                if (!is_iface && (opts.contains("scope") || !t["linkScopes"].contains(entry)))
                    t["linkScopes"][entry] = link_scope;
            }
        }
        prune_target_kit_links(c, name);
    } else if (opts.contains("links") || (!yes && opts.empty())) {
        select_links(c, name, opts, yes);
    }
    if (opts.contains("scope") && t.at("kind") != "INTERFACE" &&
        !opts.contains("defines") && !opts.contains("addDefine") &&
        !opts.contains("removeDefine") && !opts.contains("defineScope") &&
        !opts.contains("addLink") && !opts.contains("removeLink")) {
        for (const auto& link : t.at("links"))
            t["linkScopes"][link.get<std::string>()] = opts.at("scope");
    }
}

} // namespace

void apply_target_entity(StructureContext& ctx, const std::string& action, const std::string& entity,
                         const std::vector<std::string>& names) {
    auto& c = ctx.c;
    const auto& old = ctx.old;
    const auto& opts = ctx.opts;
    const bool yes = ctx.yes;
    const std::string name = names.empty() ? std::string{} : names.front();
    const bool batch = names.size() > 1;

    if (action == "add") {
        require(!batch || (!opts.contains("namespace") && !opts.contains("includePrefix") && !opts.contains("exportMacro")),
                "Cannot use --namespace, --include-prefix, or --export-macro when adding multiple targets");
        const auto kind = choose(opts, "type", "Target type",
                                 entity == "exe" ? "EXECUTABLE" : "STATIC", yes,
                                 {"STATIC", "SHARED", "INTERFACE", "EXECUTABLE"});
        const bool library = kind != "EXECUTABLE";
        const bool header_only = kind == "INTERFACE";
        require(library || (!opts.contains("includePrefix") && !opts.contains("exportMacro")),
                "--include-prefix and --export-macro are only supported on library targets");
        for (const auto& tname : names) {
            const auto default_ns = c.at("namespace").get<std::string>() + "::" + identifier(tname);
            const auto ns = batch ? default_ns : choose(opts, "namespace", "C++ namespace", default_ns, yes);
            const auto dir = std::string(library ? "libraries/" : "apps/") + tname;
            auto new_target = make_target(tname, kind, ns, dir);
            if (library && !batch) {
                if (opts.contains("includePrefix")) {
                    new_target["includePrefix"] = opts.at("includePrefix").get<std::string>();
                    if (!opts.contains("exportMacro"))
                        new_target["exportMacro"] = derive_export_macro(new_target.at("includePrefix"));
                }
                if (opts.contains("exportMacro")) {
                    new_target["exportMacro"] = opts.at("exportMacro").get<std::string>();
                }
            }
            c["targets"].push_back(std::move(new_target));
            const auto lib_stem = library ? library_entry_stem(tname) : std::string{};
            if (header_only) {
                const auto& t = c["targets"].back();
                const auto header = dir + "/include/" + include_prefix(t) + "/" + lib_stem + header_extension(c);
                add_file(c, header, tname, "public");
                ctx.reserve(header, guarded_header(c, header, "namespace " + ns + " {\ninline void initialize() {}\n}\n"));
            } else {
                const auto path = dir + "/src/" + (library ? lib_stem : std::string("main")) + source_extension(c);
                add_file(c, path, tname, library ? "public" : "internal");
                if (library) {
                    const auto& t = c["targets"].back();
                    const auto header = dir + "/include/" + include_prefix(t) + "/" + lib_stem + header_extension(c);
                    add_file(c, header, tname, "public");
                    ctx.reserve(header,
                                guarded_header(c, header,
                                               "#include \"" + include_prefix(t) + "/export" + header_extension(c) +
                                                   "\"\n\nnamespace " + ns + " {\n" + export_macro(t) +
                                                   " void initialize();\n}\n"));
                    ctx.reserve(path, owned_source_banner() + "#include \"" + include_prefix(t) +
                                          "/" + lib_stem + header_extension(c) + "\"\n\nnamespace " + ns +
                                          " {\nvoid initialize() {}\n}\n");
                } else {
                    ctx.reserve(path, owned_source_banner() + "int main() {\n    return 0;\n}\n");
                }
            }
        }
        update_apps(c);
        select_links(c, names.front(), opts, yes);
        auto& first = find_entry(c["targets"], "name", names.front());
        if (opts.contains("scope") && !header_only)
            for (const auto& link : first.at("links"))
                first["linkScopes"][link.get<std::string>()] = opts.at("scope");
        apply_target_flags(first, opts);
        if (!yes && opts.empty() && confirm("Configure compile macros (defines)", false))
            manage_defines_interactive(first);
        if (!yes && opts.empty() &&
            confirm("Configure advanced build options (assets, PCH, Unity Build, GUI, compile/link flags)", false))
            manage_advanced_target_options_interactive(first);
        if (batch) {
            const Json shared_template = find_entry(c["targets"], "name", names.front());
            for (std::size_t i = 1; i < names.size(); ++i) {
                auto& t = find_entry(c["targets"], "name", names[i]);
                for (const auto* field : {"links", "linkScopes", "defines", "defineScopes", "systemLibs",
                                          "warningsAsErrors", "pch", "unityBuild", "gui", "exceptions",
                                          "rtti", "compileOptions", "linkOptions", "assets"}) {
                    if (shared_template.contains(field)) t[field] = shared_template.at(field);
                    else t.erase(field);
                }
            }
        }
    } else if (action == "remove") {
        const bool force = opts.value("force", false);
        std::set<std::string> removing(names.begin(), names.end());
        for (const auto& tname : names) {
            auto& t = find_entry(c["targets"], "name", tname);
            require(!t.value("test", false), "Use edit/remove test to manage a test runner");
        }

        struct DependentTest {
            std::string name;
            std::string target;
            std::string runner;
        };
        std::vector<DependentTest> dep_tests;
        std::set<std::string> runners_to_remove;
        for (const auto& test : c.value("testCases", Json::array())) {
            const auto subj = test.at("target").get<std::string>();
            if (removing.contains(subj)) {
                const auto r = test.at("runner").get<std::string>();
                dep_tests.push_back({test.at("name").get<std::string>(), subj, r});
                if (!r.empty()) runners_to_remove.insert(r);
            }
        }

        std::set<std::string> all_removed_targets = removing;
        all_removed_targets.insert(runners_to_remove.begin(), runners_to_remove.end());

        std::vector<std::pair<std::string, std::string>> dep_target_links;
        for (const auto& other : c.at("targets")) {
            const auto oname = other.at("name").get<std::string>();
            if (all_removed_targets.contains(oname)) continue;
            for (const auto& link : other.at("links")) {
                const auto lname = link.get<std::string>();
                if (all_removed_targets.contains(lname))
                    dep_target_links.emplace_back(oname, lname);
            }
        }

        std::set<std::string> removed_kits;
        for (const auto& k : c.at("kits")) {
            if (all_removed_targets.contains(k.at("target").get<std::string>()))
                removed_kits.insert(k.at("name").get<std::string>());
        }
        std::vector<std::pair<std::string, std::string>> dep_kit_links;
        for (const auto& k : c.at("kits")) {
            if (all_removed_targets.contains(k.at("target").get<std::string>())) continue;
            for (const auto& dk : k.at("depends")) {
                const auto dk_name = dk.get<std::string>();
                if (removed_kits.contains(dk_name))
                    dep_kit_links.emplace_back(k.at("name").get<std::string>(), dk_name);
            }
        }

        if (!dep_tests.empty() || !dep_target_links.empty() || !dep_kit_links.empty()) {
            if (!force && (yes || is_json_mode())) {
                if (!dep_tests.empty()) {
                    throw CmintError(
                        ErrorCode::Conflict,
                        "Target still has test " + dep_tests.front().name +
                            "; remove or retarget the test first, or pass --force to remove dependent tests and links");
                }
                if (!dep_target_links.empty()) {
                    throw CmintError(
                        ErrorCode::Conflict,
                        "Library is still linked by " + dep_target_links.front().first +
                            "; edit its --links first, or pass --force to unlink and remove anyway");
                }
                throw CmintError(
                    ErrorCode::Conflict,
                    "Kit '" + dep_kit_links.front().second +
                        "' is still depended on by kit '" + dep_kit_links.front().first +
                        "'; edit its --depends first, or pass --force to unlink and remove anyway");
            }
            for (const auto& [other_t, linked_t] : dep_target_links) {
                ctx.structural_remove_warnings.push_back(
                    "target '" + other_t + "' links '" + linked_t + "' (unlink '" + linked_t + "')");
            }
            for (const auto& dt : dep_tests) {
                ctx.structural_remove_warnings.push_back(
                    "test '" + dt.name + "' targets '" + dt.target + "'" +
                    (dt.runner.empty() ? std::string(" (remove test)")
                                       : " (remove test and runner '" + dt.runner + "')"));
            }
            for (const auto& [other_k, dep_k] : dep_kit_links) {
                ctx.structural_remove_warnings.push_back(
                    "kit '" + other_k + "' depends on kit '" + dep_k + "' (unlink '" + dep_k + "')");
            }
        }

        if (!dep_target_links.empty()) {
            for (auto& other : c["targets"]) {
                const auto oname = other.at("name").get<std::string>();
                if (all_removed_targets.contains(oname)) continue;
                auto& links = other["links"];
                links.erase(std::remove_if(links.begin(), links.end(), [&](const Json& l) {
                    return all_removed_targets.contains(l.get<std::string>());
                }), links.end());
                if (other.contains("linkScopes") && other["linkScopes"].is_object()) {
                    for (const auto& rt : all_removed_targets) other["linkScopes"].erase(rt);
                }
            }
        }
        if (!dep_kit_links.empty()) {
            for (auto& k : c["kits"]) {
                if (all_removed_targets.contains(k.at("target").get<std::string>())) continue;
                auto& deps = k["depends"];
                deps.erase(std::remove_if(deps.begin(), deps.end(), [&](const Json& dk) {
                    return removed_kits.contains(dk.get<std::string>());
                }), deps.end());
            }
        }
        if (!dep_tests.empty() && c.contains("testCases")) {
            auto& cases = c["testCases"];
            cases.erase(std::remove_if(cases.begin(), cases.end(), [&](const Json& tc) {
                return removing.contains(tc.at("target").get<std::string>());
            }), cases.end());
        }
        for (const auto& tname : all_removed_targets) {
            ctx.erase_files([&](const Json& f) { return f.at("target") == tname; }, force);
            for (const auto* group : {"targets", "kits", "classes"}) {
                auto& entries = c[group];
                const auto key = std::string(group) == "targets" ? "name" : "target";
                entries.erase(std::remove_if(entries.begin(), entries.end(),
                                             [&](const Json& e) { return e.at(key) == tname; }),
                              entries.end());
            }
        }
    } else {
        auto& t = find_entry(c["targets"], "name", name);
        if (t.value("test", false)) {
            require(has_only_runner_build_flags(opts), "Use edit/remove test to manage a test runner");
            require(!opts.contains("links") || (!opts.contains("addLink") && !opts.contains("removeLink")),
                    "Cannot combine --links with --add-link or --remove-link");
            apply_incremental_links(c, t, name, false, opts, yes);
            apply_target_flags(t, opts);
            update_apps(c);
            return;
        }
        const bool library = t.at("kind") != "EXECUTABLE";
        require(library || (!opts.contains("includePrefix") && !opts.contains("exportMacro")),
                "--include-prefix and --export-macro are only supported on library targets");
        require(!opts.contains("links") || (!opts.contains("addLink") && !opts.contains("removeLink")),
                "Cannot combine --links with --add-link or --remove-link");

        const auto old_ns = t.at("namespace").get<std::string>();
        const auto old_root = t.at("root").get<std::string>();
        const auto before_root = prefix(t);
        const auto old_inc_prefix = include_prefix(t);
        const auto old_export = export_macro(t);

        const auto renamed = choose(opts, "name", "Target name", name, ctx.edit_yes("name"));
        std::string default_ns = old_ns;
        if (library && renamed != name && !yes) {
            const auto proj_ns = c.at("namespace").get<std::string>();
            if (detail::is_core_library(c, t) && old_ns == proj_ns) {
                std::string cand = identifier(renamed);
                if (renamed.size() > 5 && renamed.ends_with("_core")) {
                    cand = identifier(renamed.substr(0, renamed.size() - 5));
                }
                if (cand != "core" && detail::is_valid_namespace_segment(cand)) default_ns = cand;
            } else if (old_ns == proj_ns + "::" + identifier(name)) {
                const auto cand = identifier(renamed);
                if (detail::is_valid_namespace_segment(cand)) default_ns = proj_ns + "::" + cand;
            }
        }
        const bool ns_yes = yes || (!opts.empty() && !opts.contains("namespace") && !(library && renamed != name));
        const auto next_ns = choose(opts, "namespace", "C++ namespace", default_ns, ns_yes);

        if (library) {
            if (t.at("kind") == "INTERFACE") {
                require(!opts.contains("type") || opts.at("type") == "INTERFACE",
                        "INTERFACE library conversion requires a new target");
            } else {
                t["kind"] = choose(opts, "type", "Library type", t.at("kind"), ctx.edit_yes("type"), {"STATIC", "SHARED"});
                require(t.at("kind") != "EXECUTABLE",
                        "Library/executable conversion requires moving business entry code; create a new target");
            }
        } else {
            require(!opts.contains("type") || opts.at("type") == "EXECUTABLE",
                    "Executable/library conversion requires a new target");
        }
        apply_incremental_links(c, t, name, library, opts, yes);
        apply_target_flags(t, opts);
        if (!yes && opts.empty() && confirm("Manage compile macros (defines)", false))
            manage_defines_interactive(t);
        if (!yes && opts.empty() &&
            confirm("Configure advanced build options (assets, PCH, Unity Build, GUI, compile/link flags)", false))
            manage_advanced_target_options_interactive(t);

        std::string next_inc_prefix = old_inc_prefix;
        std::string next_export = old_export;
        if (library) {
            if (opts.contains("includePrefix")) {
                next_inc_prefix = opts.at("includePrefix").get<std::string>();
            } else if (next_ns != old_ns && old_inc_prefix == derive_include_prefix(old_ns)) {
                next_inc_prefix = derive_include_prefix(next_ns);
            }
            if (opts.contains("exportMacro")) {
                next_export = opts.at("exportMacro").get<std::string>();
            } else if (next_inc_prefix != old_inc_prefix && old_export == derive_export_macro(old_inc_prefix)) {
                next_export = derive_export_macro(next_inc_prefix);
            }
        } else if (next_ns != old_ns) {
            next_inc_prefix = derive_include_prefix(next_ns);
            next_export = derive_export_macro(next_inc_prefix);
        }

        std::string next_root = old_root;
        if (renamed != name && !old_root.empty()) {
            if (old_root == "libraries/" + name) next_root = "libraries/" + renamed;
            else if (old_root == "apps/" + name) next_root = "apps/" + renamed;
        }
        const std::string after_root = next_root.empty() ? std::string{} : next_root + "/";

        const auto before_pub_dir = before_root + "include/" + old_inc_prefix + "/";
        const auto after_pub_dir = after_root + "include/" + next_inc_prefix + "/";
        const auto before_src_dir = before_root + "src/";
        const auto after_src_dir = after_root + "src/";
        const auto old_lib_stem = library ? library_entry_stem(name) : std::string{};
        const auto new_lib_stem = library ? library_entry_stem(renamed) : std::string{};
        for (const auto& f : old.at("files")) {
            if (f.at("target") != name) continue;
            const auto path = f.at("path").get<std::string>();
            const bool can_rename_entry =
                library && renamed != name && f.at("kit").get<std::string>().empty() && !is_class_owned_file(old, path);
            std::string dest = path;
            if (library && (next_inc_prefix != old_inc_prefix || after_root != before_root || can_rename_entry) &&
                path.starts_with(before_pub_dir)) {
                auto rel = path.substr(before_pub_dir.size());
                if (can_rename_entry) rel = rename_entry_leaf(rel, old_lib_stem, new_lib_stem);
                dest = after_pub_dir + rel;
            } else if (library && (after_root != before_root || can_rename_entry) &&
                       path.starts_with(before_src_dir)) {
                auto rel = path.substr(before_src_dir.size());
                if (can_rename_entry) rel = rename_entry_leaf(rel, old_lib_stem, new_lib_stem);
                dest = after_src_dir + rel;
            } else if (after_root != before_root && !before_root.empty() && path.starts_with(before_root)) {
                dest = after_root + path.substr(before_root.size());
            }
            if (dest != path) ctx.move(path, dest);
        }

        if (library) {
            if (next_inc_prefix != old_inc_prefix) {
                for (const char* stem : {"export", "version"}) {
                    const auto leaf = std::string(stem) + header_extension(c);
                    ctx.generated_include_renames.emplace_back(old_inc_prefix + "/" + leaf,
                                                               next_inc_prefix + "/" + leaf);
                }
                const auto old_stem = derive_macro_stem(old_inc_prefix);
                const auto new_stem = derive_macro_stem(next_inc_prefix);
                if (old_stem != new_stem) {
                    for (const char* suffix : {"_VERSION_MAJOR", "_VERSION_MINOR",
                                               "_VERSION_PATCH", "_VERSION_STRING"}) {
                        ctx.macro_renames.emplace_back(old_stem + suffix, new_stem + suffix);
                    }
                }
            }
            if (next_export != old_export) {
                ctx.macro_renames.emplace_back(old_export, next_export);
                ctx.macro_renames.emplace_back(old_export + "_STATIC", next_export + "_STATIC");
            }
        }

        t["root"] = next_root;
        t["includePrefix"] = next_inc_prefix;
        t["exportMacro"] = next_export;
        if (next_ns != old_ns) {
            ctx.old_class = old_ns;
            ctx.new_class = next_ns;
            ctx.is_namespace_rename = true;
            t["namespace"] = next_ns;
            for (auto& k : c["kits"]) {
                const auto ns = k.at("namespace").get<std::string>();
                if (k.at("target") == name && ns.starts_with(ctx.old_class + "::"))
                    k["namespace"] = ctx.new_class + ns.substr(ctx.old_class.size());
            }
            // Protect sibling targets/kits whose namespaces share `old_class::...` prefix.
            for (const auto& other_t : c.at("targets")) {
                if (other_t.at("name") == name) continue;
                const auto ons = other_t.at("namespace").get<std::string>();
                if (ons.starts_with(ctx.old_class + "::")) ctx.protected_ns_prefixes.push_back(ons);
            }
            for (const auto& other_k : c.at("kits")) {
                const auto kns = other_k.at("namespace").get<std::string>();
                if (kns.starts_with(ctx.old_class + "::")) ctx.protected_ns_prefixes.push_back(kns);
            }
        }
        const auto final_kind = t.at("kind").get<std::string>();
        if (renamed != name) {
            ctx.rename_target(name, renamed);
        }
        if (next_root.empty() && library && final_kind != "INTERFACE") c["libraryType"] = final_kind;
    }
    update_apps(c);
}

} // namespace cmint::structure_detail
