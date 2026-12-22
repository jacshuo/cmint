#include "structure_internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>

namespace cmint {
using detail::require;
using detail::to_lower_copy;
using detail::upper_copy;

namespace structure_detail {

bool StructureContext::edit_yes(const char* key) const {
    return yes || (!opts.empty() && !opts.contains(key));
}

void StructureContext::reserve(const std::string& p, const std::string& text) {
    require(!fs::exists(project_path(root, p)), "Destination already exists: " + p, ErrorCode::Conflict);
    require(!changes.contains(p), "Duplicate file in batch: " + p, ErrorCode::Conflict);
    changes[p] = text;
    expected_sources[p] = std::nullopt;
}

void StructureContext::move(const std::string& from, const std::string& to) {
    if (from == to) return;
    normalize_source_path(to);
    const auto dst_full = project_path(root, to);
    const auto src_full = project_path(root, from);
    const bool case_only_rename = to_lower_copy(from) == to_lower_copy(to);
    bool same_inode = false;
    if (case_only_rename && fs::exists(dst_full) && fs::exists(src_full)) {
        std::error_code ec;
        same_inode = fs::equivalent(src_full, dst_full, ec) && !ec;
    }
    require(same_inode || !fs::exists(dst_full), "Destination already exists: " + to, ErrorCode::Conflict);
    require(!moves.contains(from), "Duplicate move: " + from, ErrorCode::Conflict);
    moves[from] = to;
    if (!same_inode) expected_sources[to] = std::nullopt;
    for (auto& f : c["files"])
        if (f.at("path") == from) f["path"] = to;
    for (auto& cls : c["classes"])
        for (const auto* field : {"header", "source"})
            if (cls.at(field) == from) cls[field] = to;
    for (auto& t : c["targets"]) {
        if (t.contains("pch") && t.at("pch").is_array()) {
            for (auto& entry : t["pch"]) {
                if (!entry.is_string()) continue;
                const auto val = trim(entry.get<std::string>());
                if (val.size() >= 3 && val.front() == '"' && val.back() == '"') {
                    const auto inner = detail::normalize_clean_relative_path(val.substr(1, val.size() - 2));
                    if (inner == from) entry = "\"" + to + "\"";
                } else if (!val.empty() && !val.starts_with('<')) {
                    if (detail::normalize_clean_relative_path(val) == from) entry = to;
                }
            }
        }
        if (t.contains("assets") && t.at("assets").is_array()) {
            for (auto& entry : t["assets"]) {
                if (!entry.is_string()) continue;
                const auto val = trim(entry.get<std::string>());
                if (val.empty() || detail::is_any_absolute_path(val)) continue;
                const auto colon = val.find(':');
                const auto src_part = colon == std::string::npos ? val : val.substr(0, colon);
                if (detail::normalize_clean_relative_path(src_part) == from) {
                    entry = (colon == std::string::npos) ? to : (to + ":" + val.substr(colon + 1));
                }
            }
        }
    }
}

void StructureContext::erase_files(const std::function<bool(const Json&)>& selected, bool /*force*/) {
    auto& entries = c["files"];
    for (const auto& f : entries) {
        if (selected(f)) {
            const auto path = f.at("path").get<std::string>();
            const auto file = project_path(root, path);
            changes[path] = std::nullopt;
            expected_sources[path] = fs::exists(file) ? std::optional(read_text(file)) : std::nullopt;
        }
    }
    entries.erase(std::remove_if(entries.begin(), entries.end(), selected), entries.end());
}

void StructureContext::rename_target(const std::string& before, const std::string& after) {
    find_entry(c["targets"], "name", before)["name"] = after;
    for (auto& entry : c["targets"])
        for (auto& link : entry["links"])
            if (link == before) {
                link = after;
                if (entry["linkScopes"].contains(before)) {
                    entry["linkScopes"][after] = entry["linkScopes"].at(before);
                    entry["linkScopes"].erase(before);
                }
            }
    for (const auto* group : {"files", "kits", "classes"})
        for (auto& entry : c[group])
            if (entry.at("target") == before) entry["target"] = after;
    if (c.contains("testCases"))
        for (auto& test : c["testCases"])
            for (const auto* field : {"target", "runner"})
                if (test.at(field) == before) test[field] = after;
}

std::string choose(const Json& opts, const std::string& key, const std::string& label,
                   const std::string& fallback, bool yes,
                   const std::vector<std::string>& choices, const InputValidator& validate,
                   bool multiple) {
    return input_value(label, fallback, choices, validate, multiple,
                       opts.contains(key) ? std::optional(opts.at(key).get<std::string>()) : std::nullopt, yes);
}

bool template_choice(const Json& opts, bool yes, bool fallback) {
    if (opts.contains("template")) return opts.at("template").get<bool>();
    return yes ? fallback : confirm("Template class (header only)", fallback);
}

std::string default_target(const Json& c) { return c.at("targets").at(0).at("name"); }

std::vector<std::string> expand_batch_names(const std::vector<std::string>& raw) {
    std::vector<std::string> result;
    std::set<std::string> seen;
    for (const auto& entry : raw) {
        for (const auto& token : split(entry, ',')) {
            const auto item = trim(token);
            if (!item.empty() && seen.insert(item).second) result.push_back(item);
        }
    }
    return result;
}

void reject_clear_selection(const std::string& value) {
    require(value != "-", "Select at least one item, or press q to cancel");
}

namespace {
bool has_option_condition_prefix(const std::string& token) {
    if (token.empty() || token.front() == '-' || token.front() == '/') return false;
    const auto colon = token.find(':');
    if (colon == std::string::npos) return false;
    const auto cond = token.substr(0, colon);
    return cond == "win" || cond == "windows" || cond == "macos" || cond == "darwin" ||
           cond == "linux" || cond == "unix" || cond == "msvc" || cond == "gcc" || cond == "clang";
}

std::string option_body_without_condition(const std::string& token) {
    if (!has_option_condition_prefix(token)) return token;
    return token.substr(token.find(':') + 1);
}

std::string rewrite_generated_includes(
    const std::string& text,
    const std::vector<std::pair<std::string, std::string>>& renames) {
    if (renames.empty()) return text;
    static const std::regex visible_inc_re("^[ \t]*#[ \t]*include\\b");
    static const std::regex dir_re(R"(^([ \t]*#[ \t]*include[ \t]*)([<"])([^">]+)([">])(.*)$)");
    std::istringstream input(text);
    std::istringstream mask(rename_identifier(text, "", "", true));
    std::string line, result;
    while (std::getline(input, line)) {
        std::string visible;
        std::getline(mask, visible);
        const bool had_cr = !line.empty() && line.back() == '\r';
        if (had_cr) line.pop_back();
        if (!visible.empty() && visible.back() == '\r') visible.pop_back();
        std::smatch match;
        if (std::regex_search(visible, visible_inc_re) && std::regex_match(line, match, dir_re)) {
            const auto target_inc = match[3].str();
            for (const auto& [from_inc, to_inc] : renames) {
                if (target_inc == from_inc) {
                    line = match[1].str() + match[2].str() + to_inc + match[4].str() + match[5].str();
                    break;
                }
            }
        }
        result += line;
        if (had_cr) result += '\r';
        if (!input.eof() || (!text.empty() && text.back() == '\n')) result += '\n';
    }
    return result;
}
} // namespace

std::vector<std::string> split_option_list(const std::string& raw) {
    const auto raw_parts = detail::split_csv_quoted(raw);
    struct Piece {
        std::string text;
        bool was_quoted{};
    };
    std::vector<Piece> pieces;
    pieces.reserve(raw_parts.size());
    for (auto p : raw_parts) {
        bool quoted = false;
        if (p.size() >= 2 && p.front() == '"' && p.back() == '"') {
            p = trim(p.substr(1, p.size() - 2));
            quoted = true;
        }
        if (!p.empty()) pieces.push_back({std::move(p), quoted});
    }
    std::vector<std::string> out;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        std::string cur = pieces[i].text;
        if (!pieces[i].was_quoted) {
            const auto body = option_body_without_condition(cur);
            if ((body == "-Wl" || body == "-Wa" || body == "-Wp") &&
                i + 1 < pieces.size() && !pieces[i + 1].was_quoted &&
                !has_option_condition_prefix(pieces[i + 1].text)) {
                cur += "," + pieces[i + 1].text;
                ++i;
            }
        }
        out.push_back(std::move(cur));
    }
    return out;
}

std::string joined(const Json& entries) {
    std::string result;
    for (const auto& entry : entries) {
        if (!result.empty()) result += ',';
        result += entry.get<std::string>();
    }
    return result.empty() ? "-" : result;
}

std::string joined_options(const Json& entries) {
    std::string result;
    for (const auto& entry : entries) {
        if (!result.empty()) result += ',';
        const auto s = entry.get<std::string>();
        if (s.find(',') != std::string::npos) result += "\"" + s + "\"";
        else result += s;
    }
    return result.empty() ? "-" : result;
}

std::string resolve_file(const Json& c, const std::string& query, bool yes) {
    std::vector<std::string> paths;
    for (const auto& file : c.at("files")) paths.push_back(file.at("path"));
    std::sort(paths.begin(), paths.end());
    if (!query.empty()) {
        const auto matches = matching(paths, query, true);
        if (matches.size() == 1) return matches.front();
        if (yes) {
            require(!matches.empty(), "No registered file matches: " + query, ErrorCode::NotFound);
            throw CmintError(ErrorCode::ValidationError,
                             "Ambiguous filename: " + query +
                                 ". Omit --yes to select a match, or narrow the filename.");
        }
    } else {
        require(!yes, "Supply a filename with --yes, or omit --yes to browse");
    }
    return pick(paths, "Select a registered file", query);
}

std::vector<std::string> resolve_files(const Json& c, const std::vector<std::string>& queries, bool yes) {
    std::vector<std::string> paths;
    for (const auto& file : c.at("files")) paths.push_back(file.at("path"));
    std::sort(paths.begin(), paths.end());
    if (queries.empty()) {
        require(!yes, "Supply a filename with --yes, or omit --yes to browse");
        return expand_batch_names({pick(paths, "Select registered file(s)", "", "", true, reject_clear_selection)});
    }
    std::vector<std::string> resolved;
    std::set<std::string> seen;
    for (const auto& query : queries) {
        const auto matches = matching(paths, query, true);
        std::vector<std::string> picked;
        if (matches.size() == 1) {
            picked.push_back(matches.front());
        } else if (yes) {
            require(!matches.empty(), "No registered file matches: " + query, ErrorCode::NotFound);
            throw CmintError(ErrorCode::ValidationError,
                             "Ambiguous filename: " + query +
                                 ". Omit --yes to select a match, or narrow the filename.");
        } else {
            picked = expand_batch_names(
                {pick(paths, "Select registered file(s)", query, "", true, reject_clear_selection)});
        }
        for (const auto& p : picked)
            if (seen.insert(p).second) resolved.push_back(p);
    }
    return resolved;
}

std::string select_target(const Json& c, const Json& opts, bool yes) {
    std::vector<std::string> choices;
    for (const auto& t : c.at("targets")) choices.push_back(t.at("name"));
    return choose(opts, "target", "Select target", default_target(c), yes, choices);
}

std::string select_visibility(const Json& c, const std::string& name, const Json& opts, bool yes,
                              const std::string& fallback) {
    const auto kind = target_ref(c, name).at("kind").get<std::string>();
    const bool executable = kind == "EXECUTABLE";
    const bool header_only = kind == "INTERFACE";
    if (executable && !opts.contains("visibility")) return "internal";
    if (header_only && !opts.contains("visibility")) return "public";
    return choose(opts, "visibility", "Visibility",
                  executable ? "internal" : header_only ? "public" : fallback, yes,
                  executable    ? std::vector<std::string>{"internal"}
                  : header_only ? std::vector<std::string>{"public"}
                                : std::vector<std::string>{"public", "internal"},
                  [&](const std::string& value) {
                      require(value == "public" || value == "internal", "Visibility must be public or internal");
                      require(value != "public" || !executable, "Executable classes/kits must be internal");
                      require(value != "internal" || !header_only, "INTERFACE library classes/kits must be public");
                  });
}

std::string select_kit(const Json& c, const Json& opts, bool yes) {
    std::vector<std::string> choices{"-"};
    for (const auto& kit : c.at("kits")) {
        if (opts.contains("target") && kit.at("target") != opts.at("target")) continue;
        if (opts.contains("visibility") && kit.at("visibility") != opts.at("visibility")) continue;
        choices.push_back(kit.at("name"));
    }
    return choose(opts, "kit", "Select kit ('-' for no kit)", "-", yes, choices,
                  [&](const std::string& name) {
                      if (name == "-") return;
                      auto kits = c.at("kits");
                      const auto& kit = find_entry(kits, "name", name);
                      require(!opts.contains("target") || kit.at("target") == opts.at("target"),
                              "Target must match its kit");
                      require(!opts.contains("visibility") || kit.at("visibility") == opts.at("visibility"),
                              "visibility must match its kit");
                  });
}

std::string derive_include_prefix(const std::string& ns) {
    auto result = ns;
    for (std::size_t pos = 0; (pos = result.find("::", pos)) != std::string::npos;)
        result.replace(pos, 2, "/");
    return result;
}

std::string derive_macro_stem(const std::string& inc_prefix) {
    auto stem = inc_prefix;
    std::replace(stem.begin(), stem.end(), '/', '_');
    return upper_copy(stem);
}

std::string derive_export_macro(const std::string& inc_prefix) {
    return derive_macro_stem(inc_prefix) + "_EXPORT";
}

std::set<std::string> valid_link_targets_for(const Json& c, const std::string& name,
                                             std::vector<std::string>* ordered_choices) {
    std::set<std::string> seen;
    auto add_choice = [&](const std::string& item) {
        if (seen.insert(item).second && ordered_choices) ordered_choices->push_back(item);
    };
    if (ordered_choices) add_choice("-");
    for (const auto& t : c.at("targets"))
        if (t.at("name") != name && t.at("kind") != "EXECUTABLE") add_choice(t.at("name"));
    for (const auto& dep : c.at("dependencies"))
        for (const auto& imported : dep.at("targets")) add_choice(imported);
    for (const auto& v : c.value("vendors", Json::array()))
        add_choice(v.at("cmakeTarget").get<std::string>());
    seen.erase("-");
    return seen;
}

void prune_target_kit_links(Json& next, const std::string& name) {
    auto& t = find_entry(next["targets"], "name", name);
    const auto all_vendors = next.value("vendors", Json::array());
    for (auto& kit : next["kits"]) {
        if (kit.at("target") != name) continue;
        if (kit.contains("packages")) {
            auto& pkgs = kit["packages"];
            pkgs.erase(std::remove_if(pkgs.begin(), pkgs.end(), [&](const Json& port) {
                const auto dep = std::find_if(next.at("dependencies").begin(), next.at("dependencies").end(),
                                              [&](const Json& d) { return d.at("port") == port; });
                if (dep == next.at("dependencies").end()) return true;
                for (const auto& imported : dep->at("targets"))
                    if (std::find(t.at("links").begin(), t.at("links").end(), imported) == t.at("links").end())
                        return true;
                return false;
            }), pkgs.end());
            if (pkgs.empty()) kit.erase("packages");
        }
        if (kit.contains("vendors")) {
            auto& vends = kit["vendors"];
            vends.erase(std::remove_if(vends.begin(), vends.end(), [&](const Json& vitem) {
                const auto found = std::find_if(all_vendors.begin(), all_vendors.end(),
                                                [&](const Json& v) { return v.at("name") == vitem; });
                if (found == all_vendors.end()) return true;
                const auto ctarget = found->at("cmakeTarget").get<std::string>();
                return std::find(t.at("links").begin(), t.at("links").end(), ctarget) == t.at("links").end();
            }), vends.end());
            if (vends.empty()) kit.erase("vendors");
        }
        if (kit.contains("depends") && kit["depends"].is_array()) {
            auto& deps = kit["depends"];
            deps.erase(std::remove_if(deps.begin(), deps.end(), [&](const Json& dep_kname) {
                const auto other = std::find_if(next.at("kits").begin(), next.at("kits").end(),
                                                [&](const Json& ok) { return ok.at("name") == dep_kname; });
                if (other == next.at("kits").end()) return true;
                if (other->at("target") == name) return false;
                return std::find(t.at("links").begin(), t.at("links").end(), other->at("target")) ==
                       t.at("links").end();
            }), deps.end());
        }
    }
}

void select_links(Json& c, const std::string& name, const Json& opts, bool yes) {
    std::vector<std::string> choices;
    (void)valid_link_targets_for(c, name, &choices);

    auto apply = [&](Json& next, const std::string& text) {
        auto& t = find_entry(next["targets"], "name", name);
        t["links"] = text == "-" ? Json::array() : Json(split(text, ','));
        auto scopes = Json::object();
        if (t.at("kind") != "INTERFACE") {
            for (const auto& link : t.at("links"))
                if (t.at("linkScopes").contains(link.get<std::string>()))
                    scopes[link.get<std::string>()] = t.at("linkScopes").at(link.get<std::string>());
        }
        t["linkScopes"] = scopes;
        prune_target_kit_links(next, name);
    };
    const auto chosen = choose(opts, "links", "Library links", joined(target_ref(c, name).at("links")),
                               yes, choices, [&](const std::string& text) {
                                   auto next = c;
                                   apply(next, text);
                                   validate_config(next);
                               }, true);
    apply(c, chosen);
}

void list_entries(const Json& c, const std::string& entity, const Json& opts) {
    const auto collection = entity == "test" ? "testCases" :
                            entity == "target" || entity == "library" || entity == "exe" ? "targets" :
                            entity == "class" ? "classes" : entity == "kit" ? "kits" : "files";
    const auto key = entity == "file" ? "path" : "name";
    auto entries = Json::array();
    for (const auto& entry : c.value(collection, Json::array())) {
        if ((entity == "library" || entity == "exe") &&
            (entry.at("kind") == "EXECUTABLE") != (entity == "exe")) continue;
        if (opts.contains("target") &&
            entry.value(entity == "target" ? "name" : "target", "") != opts.at("target").get<std::string>()) continue;
        if (opts.contains("kit") && entry.value("kit", "") !=
            (opts.at("kit") == "-" ? "" : opts.at("kit").get<std::string>())) continue;
        if (search_key(entry.at(key)).find(search_key(opts.value("filter", ""))) == std::string::npos) continue;
        entries.push_back(entry);
    }
    std::sort(entries.begin(), entries.end(), [&](const Json& a, const Json& b) {
        return a.at(key).get<std::string>() < b.at(key).get<std::string>();
    });
    if (opts.value("json", false)) {
        if (entity == "target" || entity == "library" || entity == "exe") {
            const auto ns = c.at("namespace").get<std::string>();
            for (auto& entry : entries) {
                entry["cmakeTarget"] = detail::cmake_target_name(c, entry);
                if (entry.at("kind") != "EXECUTABLE") {
                    entry["alias"] = ns + "::" + entry.at("name").get<std::string>();
                }
            }
        }
        std::cout << json_text(entries);
        return;
    }
    const auto size = opts.value("pageSize", 20), page = opts.value("page", 1);
    require(size >= 1 && size <= 100 && page >= 1, "Invalid page/page size");
    const auto pages = std::max<std::size_t>(1, (entries.size() + size - 1) / size);
    const bool all = opts.value("all", false);
    require(all || static_cast<std::size_t>(page) <= pages,
            "Page out of range; last page is " + std::to_string(pages));
    const auto start = all ? 0 : (static_cast<std::size_t>(page) - 1) * size;
    const auto end = all ? entries.size() : std::min(entries.size(), start + size);
    std::cout << terminal::color(terminal::heading) << entity << " - " << entries.size() << " matches"
              << terminal::color(terminal::reset);
    if (!all) std::cout << "; page " << page << '/' << pages;
    std::cout << '\n';
    for (auto i = start; i < end; ++i) {
        const auto& entry = entries[i];
        std::cout << "  " << std::setw(3) << i + 1 << "  " << entry.at(key).get<std::string>();
        if (entry.contains("target")) std::cout << "  [" << entry.at("target").get<std::string>()
            << (entry.value("kit", "").empty() ? "" : " / " + entry.at("kit").get<std::string>()) << ']';
        if (entry.contains("kind")) std::cout << "  " << entry.at("kind").get<std::string>();
        if (entry.contains("visibility")) std::cout << "  " << entry.at("visibility").get<std::string>();
        if (entity == "kit" && entry.value("template", false)) std::cout << "  [template]";
        if (entity == "class" && entry.value("template", false)) {
            std::cout << "  <" << entry.value("templateParams", std::string("typename T")) << ">";
            if (!entry.value("source", std::string()).empty()) std::cout << " [split]";
        }
        if (entity == "test")
            std::cout << "  " << entry.at("type").get<std::string>()
                      << (entry.at("enabled") == true ? " enabled" : " disabled")
                      << "  runner=" << (entry.at("type") == "unit"
                          ? entry.at("runner") : entry.at("target")).get<std::string>();
        std::cout << '\n';
    }
    if (entries.empty()) std::cout << "  No matches. Broaden --filter or remove target/kit filters.\n";
    if (!all && end < entries.size())
        std::cout << "  More: --page " << page + 1 << " | narrow with --filter TEXT, --target NAME"
                  << " | --all | --json for scripts\n";
}

bool has_only_runner_build_flags(const Json& opts) {
    if (opts.empty()) return false;
    static const std::set<std::string> allowed{
        "defines", "addDefine", "removeDefine", "defineScope",
        "systemLibs", "warningsAsErrors", "pch", "unityBuild",
        "exceptions", "rtti", "compileOptions", "linkOptions",
        "assets", "addAsset", "removeAsset",
        "links", "addLink", "removeLink", "scope"
    };
    for (const auto& [k, _] : opts.items()) {
        if (!allowed.contains(k)) return false;
    }
    return true;
}

namespace {

StructurePlan prepare_structure(const fs::path& root, const Json& old, const std::string& action,
                                const std::string& entity, const std::vector<std::string>& names,
                                const Json& opts, bool yes, bool dry_run) {
    if (action == "add" && entity != "file") {
        require(!names.empty(), "Supply at least one " + entity + " name");
    }
    for (const auto& f : old.at("files")) project_path(root, f.at("path"));
    StructureContext ctx{root, old, old, opts, yes, dry_run, {}, {}, {}, {}, {}, false, {}, {}, {}, {}};

    if (entity == "test") {
        apply_test_entity(ctx, action, names);
    } else if (entity == "target" || entity == "library" || entity == "exe") {
        apply_target_entity(ctx, action, entity, names);
    } else if (entity == "kit") {
        apply_kit_entity(ctx, action, names);
    } else if (entity == "class") {
        apply_class_entity(ctx, action, names);
    } else if (entity == "file") {
        apply_file_entity(ctx, action, names);
    } else {
        throw CmintError(ErrorCode::ValidationError, "Unknown structure entity: " + entity);
    }

    auto& c = ctx.c;
    const bool force = opts.value("force", false);
    if (action == "remove") {
        std::map<std::string, std::string> deleted;
        for (const auto& [path, content] : ctx.changes)
            if (!content) deleted[path] = path + ".removed";
        if (!deleted.empty()) {
            for (auto& t : c["targets"]) {
                if (!t.contains("pch") || !t.at("pch").is_array()) continue;
                const auto tname = t.at("name").get<std::string>();
                auto& pch = t["pch"];
                for (auto it = pch.begin(); it != pch.end();) {
                    if (!it->is_string()) {
                        ++it;
                        continue;
                    }
                    const auto raw = trim(it->get<std::string>());
                    std::string rel;
                    if (raw.size() >= 3 && raw.front() == '"' && raw.back() == '"') {
                        rel = detail::normalize_clean_relative_path(raw.substr(1, raw.size() - 2));
                    } else if (!raw.empty() && !raw.starts_with('<')) {
                        rel = detail::normalize_clean_relative_path(raw);
                    }
                    if (!rel.empty() && deleted.contains(rel)) {
                        if (!force && (yes || is_json_mode())) {
                            throw CmintError(
                                ErrorCode::Conflict,
                                "File '" + rel + "' is used in --pch of target '" + tname +
                                    "'; update --pch first, or pass --force");
                        }
                        ctx.structural_remove_warnings.push_back(
                            "target '" + tname + "' precompiled header '" + rel + "' (removed from pch)");
                        it = pch.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (pch.empty()) t.erase("pch");
            }
        }
    }

    validate_config(c);
    bool confirmed_remove = false;
    if (action == "remove") {
        std::map<std::string, std::string> deleted;
        for (const auto& [path, content] : ctx.changes)
            if (!content) deleted[path] = path + ".removed";
        std::vector<IncludeReference> refs;
        for (const auto& f : old.at("files")) {
            const auto path = f.at("path").get<std::string>();
            if (deleted.contains(path) || !fs::exists(project_path(root, path))) continue;
            const auto disk_content = read_text(project_path(root, path));
            ctx.expected_sources[path] = disk_content;
            const auto& content = (ctx.changes.contains(path) && ctx.changes.at(path).has_value())
                ? *ctx.changes.at(path)
                : disk_content;
            auto file_refs = find_removed_include_references(old, f, path, content, deleted);
            refs.insert(refs.end(), file_refs.begin(), file_refs.end());
        }
        if (!ctx.structural_remove_warnings.empty() || !refs.empty()) {
            if (force) {
                if (!ctx.structural_remove_warnings.empty()) {
                    std::cout << "Warning: Automatically cleaned up project dependencies on removed item(s):\n";
                    for (const auto& w : ctx.structural_remove_warnings) {
                        std::cout << "  - " << w << '\n';
                        record_warning("Auto-cleaned dependency: " + w);
                    }
                }
                if (!refs.empty()) {
                    std::cout << "Warning: The following source files still include file(s) being removed "
                                 "(update them manually):\n";
                    for (const auto& r : refs) {
                        std::cout << "  - " << r.source_path << ':' << r.line_number << ": "
                                  << r.directive << " -> " << r.removed_path << '\n';
                        record_warning("Dangling #include at " + r.source_path + ":" +
                                       std::to_string(r.line_number) + ": " + r.directive + " -> " + r.removed_path);
                    }
                }
            } else if (!yes && !is_json_mode()) {
                if (!ctx.structural_remove_warnings.empty()) {
                    std::cout << "Warning: Item(s) being removed are still referenced in project dependencies:\n";
                    for (const auto& w : ctx.structural_remove_warnings)
                        std::cout << "  - " << w << '\n';
                }
                if (!refs.empty()) {
                    std::cout << "Warning: The following source files still include file(s) being removed:\n";
                    for (const auto& r : refs) {
                        std::cout << "  - " << r.source_path << ':' << r.line_number << ": "
                                  << r.directive << " -> " << r.removed_path << '\n';
                    }
                }
                for (const auto& [p, text] : ctx.changes)
                    if (!text) std::cout << "remove " << p << '\n';
                const std::string base_confirm_msg = (!ctx.structural_remove_warnings.empty() && !refs.empty())
                    ? "Force remove anyway and clean up dependencies (update #include references manually)"
                    : !ctx.structural_remove_warnings.empty()
                        ? "Force remove anyway and automatically clean up these dependencies"
                        : "Force remove these files anyway (you will need to update those #include references manually)";
                const std::string confirm_msg = dry_run
                    ? (base_confirm_msg + " (dry-run preview)")
                    : base_confirm_msg;
                if (!confirm(confirm_msg, false,
                             "Files listed above will be permanently removed from disk and references auto-unlinked. "
                             "Any remaining #include directives must be cleaned up manually (or restored via Git).",
                             true))
                    throw InputCancelled("Cancelled; project unchanged");
                confirmed_remove = true;
            } else if (!refs.empty()) {
                throw CmintError(ErrorCode::Conflict, format_removed_include_references(refs));
            }
        }
    }

    if (!ctx.moves.empty() || !ctx.old_class.empty() ||
        !ctx.macro_renames.empty() || !ctx.generated_include_renames.empty()) {
        for (const auto& f : old.at("files")) {
            const auto path = f.at("path").get<std::string>();
            if (ctx.changes.contains(path) && !ctx.changes.at(path).has_value()) continue;
            const auto disk_file = project_path(root, path);
            if (!fs::is_regular_file(disk_file)) {
                if (ctx.moves.contains(path))
                    throw CmintError(ErrorCode::NotFound, "Registered file missing: " + path);
                continue;
            }
            const auto disk_original = read_text(disk_file);
            ctx.expected_sources[path] = disk_original;
            const auto base_text = (ctx.changes.contains(path) && ctx.changes.at(path).has_value())
                ? *ctx.changes.at(path)
                : disk_original;
            const auto next_path = ctx.moves.contains(path) ? ctx.moves.at(path) : path;
            auto text = rewrite_includes(old, c, f, next_path, base_text, ctx.moves);
            text = rewrite_generated_includes(text, ctx.generated_include_renames);
            for (const auto& cls : c.at("classes")) {
                if (cls.at("header") != next_path || cls.at("template") == true) continue;
                const auto previous =
                    std::find_if(old.at("classes").begin(), old.at("classes").end(),
                                 [&](const Json& entry) { return entry.at("header") == path; });
                if (previous != old.at("classes").end() && previous->at("visibility") != cls.at("visibility"))
                    text = change_class_export(text, cls, target_ref(c, cls.at("target")),
                                               cls.at("visibility") == "public", header_extension(c));
            }
            if (next_path != path) {
                const auto to = source_guard(next_path);
                for (const auto& from : {source_guard(path), legacy_source_guard(path)}) {
                    text = rename_identifier(text, from, to);
                    const auto comment = "#endif // " + from;
                    const auto pos = text.find(comment);
                    if (pos != std::string::npos) text.replace(pos, comment.size(), "#endif // " + to);
                }
                ctx.changes[path] = std::nullopt;
            }
            for (const auto& [old_m, new_m] : ctx.macro_renames) {
                text = rename_identifier(text, old_m, new_m);
            }
            if (!ctx.old_class.empty()) {
                text = rename_identifier(text, ctx.old_class, ctx.new_class, false,
                                         ctx.protected_ns_prefixes, ctx.is_namespace_rename);
            }
            if (next_path != path || text != disk_original) ctx.changes[next_path] = text;
        }
        // Handle newly created files in this transaction that were also moved or need class renaming.
        for (const auto& [from, to] : ctx.moves) {
            const bool in_old = std::any_of(old.at("files").begin(), old.at("files").end(),
                                            [&](const Json& f) { return f.at("path") == from; });
            if (in_old || !ctx.changes.contains(from) || !ctx.changes.at(from).has_value()) continue;
            auto text = *ctx.changes.at(from);
            const auto cur_it = std::find_if(c.at("files").begin(), c.at("files").end(),
                                             [&](const Json& f) { return f.at("path") == to; });
            if (cur_it != c.at("files").end()) {
                Json synth_file = *cur_it;
                synth_file["path"] = from;
                text = rewrite_includes(old, c, synth_file, to, text, ctx.moves);
            }
            text = rewrite_generated_includes(text, ctx.generated_include_renames);
            const auto old_guard = source_guard(from), new_guard = source_guard(to);
            text = rename_identifier(text, old_guard, new_guard);
            const auto comment = "#endif // " + old_guard;
            const auto pos = text.find(comment);
            if (pos != std::string::npos) text.replace(pos, comment.size(), "#endif // " + new_guard);
            for (const auto& [old_m, new_m] : ctx.macro_renames) {
                text = rename_identifier(text, old_m, new_m);
            }
            if (!ctx.old_class.empty()) {
                text = rename_identifier(text, ctx.old_class, ctx.new_class, false,
                                         ctx.protected_ns_prefixes, ctx.is_namespace_rename);
            }
            ctx.changes.erase(from);
            ctx.expected_sources.erase(from);
            ctx.changes[to] = text;
            if (!ctx.expected_sources.contains(to)) ctx.expected_sources[to] = std::nullopt;
        }
    }

    if (action == "remove" && !yes && !dry_run && !confirmed_remove) {
        for (const auto& [p, text] : ctx.changes)
            if (!text) std::cout << "remove " << p << '\n';
        if (!confirm("Delete these business files and update the project", false,
                     "Listed files will be permanently deleted from disk and removed from CMake targets. Restore via Git if needed.",
                     true))
            throw InputCancelled("Cancelled; project unchanged");
    }
    return {std::move(c), std::move(ctx.changes), std::move(ctx.expected_sources)};
}

} // namespace
} // namespace structure_detail

void structure_command(const fs::path& destination, const std::string& action, const std::string& entity,
                       const std::vector<std::string>& requested_names, const Json& options, bool yes,
                       bool dry_run) {
    using namespace structure_detail;
    const auto root = resolve_project_root(destination);
    const auto old = project_config(root);
    validate_config(old);
    require(old.contains("targets"), "Project has no structure registry; create a new project");
    if (action == "list") {
        list_entries(old, entity, options);
        return;
    }
    auto names = expand_batch_names(requested_names);
    auto opts = options;
    std::optional<StructurePlan> plan;
    for (;;) {
        if (action != "add" && entity != "file") {
            const auto group = entity == "test" ? "testCases" :
                               entity == "kit" ? "kits" : entity == "class" ? "classes" : "targets";
            if (yes) {
                require(!old.value(group, Json::array()).empty(),
                        "No items available: " + entity, ErrorCode::NotFound);
                require(!names.empty(), "Supply a " + entity + " name with --yes, or omit --yes to browse");
            } else {
                const bool allow_runner_target =
                    action == "edit" && entity == "target" && !names.empty() && has_only_runner_build_flags(opts);
                std::vector<std::string> choices;
                for (const auto& entry : old.value(group, Json::array())) {
                    if (group == std::string("targets")) {
                        if (entry.value("test", false) && !allow_runner_target) continue;
                        if (entity == "library" && entry.at("kind") == "EXECUTABLE") continue;
                        if (entity == "exe" && entry.at("kind") != "EXECUTABLE") continue;
                    }
                    choices.push_back(entry.at("name"));
                }
                require(!choices.empty(), "No items available: " + entity, ErrorCode::NotFound);
                if (action == "remove") {
                    if (names.empty()) {
                        names = expand_batch_names({pick(choices, "Select " + entity + "(s)", "", "", true,
                                                         reject_clear_selection)});
                    } else {
                        std::vector<std::string> resolved;
                        std::set<std::string> seen;
                        for (const auto& query : names) {
                            const auto matches = matching(choices, query, true);
                            const auto picked = matches.size() == 1
                                ? std::vector<std::string>{matches.front()}
                                : expand_batch_names({pick(choices, "Select " + entity + "(s)", query, "", true,
                                                           reject_clear_selection)});
                            for (const auto& item : picked)
                                if (seen.insert(item).second) resolved.push_back(item);
                        }
                        names = std::move(resolved);
                    }
                } else {
                    const auto query = names.empty() ? std::string{} : names.front();
                    const auto matches = matching(choices, query, true);
                    names = {!query.empty() && matches.size() == 1 ? matches.front()
                                                                   : pick(choices, "Select " + entity, query)};
                }
            }
        } else if (action == "add" && entity != "file" && names.empty()) {
            require(!yes, "Supply a " + entity + " name with --yes");
            names = expand_batch_names({input_value(
                "New " + entity + " name(s) (comma-separated for batch)", "", {},
                [](const std::string& v) {
                    require(!expand_batch_names({v}).empty(), "Enter at least one name");
                })});
        }
        try {
            plan = prepare_structure(root, old, action, entity, names, opts, yes, dry_run);
            break;
        } catch (const InputCancelled&) {
            throw;
        } catch (const fs::filesystem_error&) {
            throw;
        } catch (const std::runtime_error& error) {
            if (yes || is_json_mode()) throw;
            if ((action == "edit" || action == "add") && !requested_names.empty() && !options.empty()) throw;
            std::cout << "  Error: " << error.what()
                      << "\n  Re-enter this operation's choices; q cancels. No changes were written.\n";
            names.clear();
            opts = options;
        }
    }
    // Saving is outside the retry loop: write/transaction failures must never replay an operation.
    save_project(root, plan->config, local_config(root), false, dry_run,
                 plan->changes, plan->expected_sources, old);
}

void structure_command(const fs::path& destination, const std::string& action, const std::string& entity,
                       const std::string& requested_name, const Json& options, bool yes, bool dry_run) {
    std::vector<std::string> names;
    if (!requested_name.empty()) names.push_back(requested_name);
    structure_command(destination, action, entity, names, options, yes, dry_run);
}

} // namespace cmint
