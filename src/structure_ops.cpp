#include "structure_internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace cmint {
using detail::require;
using detail::to_lower_copy;
using detail::upper_copy;
using namespace structure_detail;

namespace {

std::string choose(const Json& opts, const std::string& key, const std::string& label,
                   const std::string& fallback, bool yes,
                   const std::vector<std::string>& choices = {}, const InputValidator& validate = {},
                   bool multiple = false) {
    return input_value(label, fallback, choices, validate, multiple,
                       opts.contains(key) ? std::optional(opts.at(key).get<std::string>()) : std::nullopt, yes);
}

bool template_choice(const Json& opts, bool yes, bool fallback = false) {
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

// Parse comma-separated compiler/linker options, respecting quoted tokens (e.g. "-Wl,--gc-sections,-z,now")
// and preserving unquoted driver pass-through prefixes (-Wl,<arg>, -Wa,<arg>, -Wp,<arg>).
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
                              const std::string& fallback = "internal") {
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

std::set<std::string> valid_link_targets_for(const Json& c, const std::string& name,
                                             std::vector<std::string>* ordered_choices = nullptr) {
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

struct StructurePlan {
    Json config;
    FileChanges changes, expected_sources;
};

StructurePlan prepare_structure(const fs::path& root, const Json& old, const std::string& action,
                                const std::string& entity, const std::vector<std::string>& names,
                                const Json& opts, bool yes, bool dry_run) {
    if (action == "add" && entity != "file") {
        require(!names.empty(), "Supply at least one " + entity + " name");
    }
    const std::string name = names.empty() ? std::string{} : names.front();
    const bool batch = names.size() > 1;
    auto c = old;
    for (const auto& f : old.at("files")) project_path(root, f.at("path"));
    FileChanges changes;
    FileChanges expected_sources;
    std::map<std::string, std::string> moves;
    std::string old_class, new_class;
    bool is_namespace_rename = false;
    std::vector<std::string> protected_ns_prefixes;
    std::vector<std::pair<std::string, std::string>> macro_renames;
    std::vector<std::pair<std::string, std::string>> generated_include_renames;
    std::vector<std::string> structural_remove_warnings;
    const auto edit_yes = [&](const char* key) {
        return yes || (!opts.empty() && !opts.contains(key));
    };

    auto reserve = [&](const std::string& p, const std::string& text) {
        require(!fs::exists(project_path(root, p)), "Destination already exists: " + p, ErrorCode::Conflict);
        require(!changes.contains(p), "Duplicate file in batch: " + p, ErrorCode::Conflict);
        changes[p] = text;
        expected_sources[p] = std::nullopt;
    };
    auto move = [&](const std::string& from, const std::string& to) {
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
    };
    auto erase_files = [&](const std::function<bool(const Json&)>& selected) {
        auto& entries = c["files"];
        for (const auto& f : entries)
            if (selected(f)) {
                const auto path = f.at("path").get<std::string>();
                const auto file = project_path(root, path);
                changes[path] = std::nullopt;
                expected_sources[path] = fs::exists(file) ? std::optional(read_text(file)) : std::nullopt;
            }
        entries.erase(std::remove_if(entries.begin(), entries.end(), selected), entries.end());
    };
    const auto rename_target = [&](const std::string& before, const std::string& after) {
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
    };

    if (entity == "test") {
        if (!c.contains("testCases")) c["testCases"] = Json::array();
        if (action == "add") {
            std::vector<std::string> subjects;
            for (const auto& t : c.at("targets"))
                if (!t.value("test", false)) subjects.push_back(t.at("name"));
            const auto owner = choose(opts, "target", "Tested target", default_target(c), yes, subjects);
            const auto& subject = target_ref(c, owner);
            const auto kind = choose(opts, "type", "Test type",
                                     subject.at("kind") == "EXECUTABLE" ? "command" : "unit", yes,
                                     subject.at("kind") == "EXECUTABLE"
                                         ? std::vector<std::string>{"unit", "command"}
                                         : std::vector<std::string>{"unit"});
            require(kind == "unit" || kind == "command", "Test type must be unit or command");
            std::string catch2_target;
            std::string gtest_target;
            std::string framework = "plain";
            if (kind == "unit") {
                for (const auto& dep : c.at("dependencies")) {
                    const auto port = to_lower_copy(dep.at("port").get<std::string>());
                    for (const auto& imp : dep.at("targets")) {
                        const auto tname = imp.get<std::string>();
                        const auto tlower = to_lower_copy(tname);
                        if (tname.find("Catch2WithMain") != std::string::npos) {
                            catch2_target = tname;
                        } else if (catch2_target.empty() &&
                                   (port == "catch2" || tlower.find("catch2") != std::string::npos)) {
                            catch2_target = tname;
                        }
                        if (tname.find("gtest_main") != std::string::npos) {
                            gtest_target = tname;
                        } else if (gtest_target.empty() &&
                                   (port == "gtest" || tlower.find("gtest") != std::string::npos)) {
                            gtest_target = tname;
                        }
                    }
                }
                const std::string detected_fw = !catch2_target.empty() ? "catch2"
                                              : !gtest_target.empty()  ? "gtest"
                                                                       : "plain";
                if (opts.contains("framework")) {
                    framework = to_lower_copy(opts.at("framework").get<std::string>());
                } else if (!yes && opts.empty()) {
                    framework = input_value("Test framework template", detected_fw,
                                            {"plain", "catch2", "gtest"}, {}, false, std::nullopt, false,
                                            {{"plain", "Zero-dependency standard C++ int main()"},
                                             {"catch2", "Catch2 TEST_CASE template (auto-links Catch2 if installed)"},
                                             {"gtest", "GoogleTest TEST template (auto-links GTest if installed)"}});
                }
                require(framework == "plain" || framework == "catch2" || framework == "gtest",
                        "Test framework must be plain, catch2 or gtest");
            }
            const auto base_links = [&] {
                auto links = Json::array();
                if (kind == "unit") {
                    if (subject.at("kind") != "EXECUTABLE") links.push_back(owner);
                    if (framework == "catch2" && !catch2_target.empty())
                        links.push_back(catch2_target);
                    else if (framework == "gtest" && !gtest_target.empty())
                        links.push_back(gtest_target);
                }
                return links;
            }();
            for (const auto& test_name : names) {
                c["testCases"].push_back(test_case(test_name, owner, kind == "unit" ? test_name : ""));
                if (kind == "unit") {
                    auto runner = make_target(test_name, "EXECUTABLE",
                                              c.at("namespace").get<std::string>() + "::tests::" + identifier(test_name),
                                              "tests/" + test_name, base_links);
                    runner["test"] = true;
                    c["targets"].push_back(runner);
                    const auto path = "tests/" + test_name + "/src/main" + source_extension(c);
                    add_file(c, path, test_name);
                    if (framework == "catch2") {
                        reserve(path, owned_source_banner() +
                                          "#include <catch2/catch_test_macros.hpp>\n\n"
                                          "TEST_CASE(\"" + test_name + " basic check\", \"[" + test_name + "]\") {\n"
                                          "    REQUIRE(1 + 1 == 2);\n"
                                          "}\n");
                    } else if (framework == "gtest") {
                        reserve(path, owned_source_banner() +
                                          "#include <gtest/gtest.h>\n\n"
                                          "TEST(" + identifier(test_name) + ", BasicCheck) {\n"
                                          "    EXPECT_EQ(1 + 1, 2);\n"
                                          "}\n");
                    } else {
                        reserve(path, owned_source_banner() + "int main() {\n    return 0;\n}\n");
                    }
                }
            }
            c["tests"] = true;
            auto& first_test = find_entry(c["testCases"], "name", names.front());
            const auto enabled = choose(opts, "enabled", "Enable test",
                                        first_test.at("enabled") == true ? "true" : "false", yes, {"true", "false"});
            require(enabled == "true" || enabled == "false", "Enabled must be true or false");
            static const std::regex timeout_re("[0-9]{1,5}");
            const auto timeout = choose(opts, "timeout", "Timeout in seconds",
                                        std::to_string(first_test.at("timeout").get<int>()), yes, {},
                                        [](const std::string& value) {
                                            require(std::regex_match(value, timeout_re) &&
                                                        std::stoi(value) >= 1 && std::stoi(value) <= 86400,
                                                    "Test timeout must be 1..86400 seconds");
                                        });
            const auto arguments = choose(opts, "args", "Arguments (JSON string array)",
                                          first_test.at("arguments").dump(), yes, {}, [](const std::string& value) {
                                              const auto parsed = Json::parse(value, nullptr, false);
                                              require(parsed.is_array() && std::all_of(parsed.begin(), parsed.end(),
                                                          [](const Json& item) { return item.is_string(); }),
                                                      "Test arguments must be a JSON string array");
                                          });
            const auto parsed_args = Json::parse(arguments);
            if (kind == "unit") {
                select_links(c, names.front(), opts, yes);
            } else {
                require(!opts.contains("links"), "Command tests use their executable's dependencies; no --links");
            }
            const auto shared_links = kind == "unit"
                ? find_entry(c["targets"], "name", names.front()).at("links")
                : Json::array();
            const auto shared_link_scopes = kind == "unit"
                ? find_entry(c["targets"], "name", names.front()).at("linkScopes")
                : Json::object();
            for (const auto& test_name : names) {
                auto& tc = find_entry(c["testCases"], "name", test_name);
                tc["enabled"] = enabled == "true";
                tc["timeout"] = std::stoi(timeout);
                tc["arguments"] = parsed_args;
                if (kind == "unit" && test_name != names.front()) {
                    auto& runner_target = find_entry(c["targets"], "name", test_name);
                    runner_target["links"] = shared_links;
                    runner_target["linkScopes"] = shared_link_scopes;
                }
            }
        } else if (action == "remove") {
            for (const auto& test_name : names) {
                auto& test = find_entry(c["testCases"], "name", test_name);
                const auto runner = test.at("runner").get<std::string>();
                if (!runner.empty()) {
                    erase_files([&](const Json& f) { return f.at("target") == runner; });
                    for (const auto* group : {"targets", "kits", "classes"}) {
                        auto& entries = c[group];
                        const auto key = std::string(group) == "targets" ? "name" : "target";
                        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                                     [&](const Json& entry) { return entry.at(key) == runner; }),
                                      entries.end());
                    }
                }
                auto& cases = c["testCases"];
                cases.erase(std::remove_if(cases.begin(), cases.end(),
                                           [&](const Json& entry) { return entry.at("name") == test_name; }),
                            cases.end());
            }
        } else {
            auto& test = find_entry(c["testCases"], "name", name);
            auto runner = test.at("runner").get<std::string>();
            require(!opts.contains("type") || test.at("type") == opts.at("type"),
                    "Changing test type requires a new test");
            std::vector<std::string> subjects;
            for (const auto& t : c.at("targets"))
                if (!t.value("test", false) &&
                    (test.at("type") == "unit" || t.at("kind") == "EXECUTABLE"))
                    subjects.push_back(t.at("name"));
            const auto owner = choose(opts, "target", "Tested target", test.at("target"), edit_yes("target"), subjects);
            const auto before = test.at("target").get<std::string>();
            test["target"] = owner;
            if (!runner.empty() && before != owner) {
                auto& t = find_entry(c["targets"], "name", runner);
                auto& links = t["links"];
                links.erase(std::remove(links.begin(), links.end(), before), links.end());
                t["linkScopes"].erase(before);
                if (target_ref(c, owner).at("kind") != "EXECUTABLE" &&
                    std::find(t["links"].begin(), t["links"].end(), owner) == t["links"].end())
                    t["links"].push_back(owner);
            }
            const auto renamed = choose(opts, "name", "Test name", name, edit_yes("name"));
            if (renamed != name) {
                test["name"] = renamed;
                if (!runner.empty()) {
                    auto& t = find_entry(c["targets"], "name", runner);
                    const auto before_root = prefix(t);
                    const auto after_root = "tests/" + renamed + "/";
                    t["root"] = "tests/" + renamed;
                    for (const auto& f : old.at("files")) {
                        if (f.at("target") != runner) continue;
                        const auto path = f.at("path").get<std::string>();
                        move(path, after_root + (path.starts_with(before_root)
                                                     ? path.substr(before_root.size())
                                                     : "src/" + fs::path(path).filename().generic_string()));
                    }
                    rename_target(runner, renamed);
                    runner = renamed;
                }
            }
            const auto enabled = choose(opts, "enabled", "Enable test",
                                        test.at("enabled") == true ? "true" : "false", edit_yes("enabled"), {"true", "false"});
            require(enabled == "true" || enabled == "false", "Enabled must be true or false");
            test["enabled"] = enabled == "true";
            static const std::regex timeout_re("[0-9]{1,5}");
            const auto timeout = choose(opts, "timeout", "Timeout in seconds",
                                        std::to_string(test.at("timeout").get<int>()), edit_yes("timeout"), {},
                                        [](const std::string& value) {
                                            require(std::regex_match(value, timeout_re) &&
                                                        std::stoi(value) >= 1 && std::stoi(value) <= 86400,
                                                    "Test timeout must be 1..86400 seconds");
                                        });
            test["timeout"] = std::stoi(timeout);
            const auto arguments = choose(opts, "args", "Arguments (JSON string array)",
                                          test.at("arguments").dump(), edit_yes("args"), {}, [](const std::string& value) {
                                              const auto parsed = Json::parse(value, nullptr, false);
                                              require(parsed.is_array() && std::all_of(parsed.begin(), parsed.end(),
                                                          [](const Json& item) { return item.is_string(); }),
                                                      "Test arguments must be a JSON string array");
                                          });
            test["arguments"] = Json::parse(arguments);
            if (!runner.empty()) {
                if (opts.contains("links") || (!yes && opts.empty())) select_links(c, runner, opts, yes);
            } else {
                require(!opts.contains("links"), "Command tests use their executable's dependencies; no --links");
            }
        }
    } else if (entity == "target" || entity == "library" || entity == "exe") {
        auto manage_defines_interactive = [](Json& t) {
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
        };

        auto peel_unconditioned_selector = [](const std::string& raw_sel) -> std::pair<bool, std::string> {
            const auto trimmed = trim(raw_sel);
            if (to_lower_copy(trimmed).starts_with("none:")) {
                return {true, trimmed.substr(5)};
            }
            return {false, trimmed};
        };

        auto apply_target_flags = [&](Json& t) {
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
                    const auto scope_val = upper_copy(trim(spec.substr(eq + 1)));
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
            if (opts.contains("scope") && t.contains("defines") &&
                !opts.contains("defines") && !opts.contains("addDefine") &&
                !opts.contains("defineScope") && !opts.contains("links")) {
                const auto scope_val = header_only ? std::string("INTERFACE") : opts.at("scope").get<std::string>();
                for (const auto& def : t.at("defines"))
                    t["defineScopes"][def.get<std::string>()] = scope_val;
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
        };

        auto manage_advanced_target_options_interactive = [](Json& t) {
            const bool header_only = t.at("kind") == "INTERFACE";
            const bool is_exe = t.at("kind") == "EXECUTABLE";
            if (!header_only) {
                const auto cur_pch = joined(t.value("pch", Json::array()));
                const auto next_pch = prompt("Precompiled headers (comma-separated, e.g. <vector>,<string>; '-' clears)",
                                             cur_pch);
                if (next_pch == "-" || next_pch.empty()) t.erase("pch");
                else t["pch"] = detail::split_csv_quoted(next_pch);
                if (confirm("Enable Unity Build (faster compilation)", t.value("unityBuild", false)))
                    t["unityBuild"] = true;
                else
                    t.erase("unityBuild");
                if (is_exe) {
                    if (confirm("Windows GUI subsystem (hide console window)", t.value("gui", false)))
                        t["gui"] = true;
                    else
                        t.erase("gui");
                }
                if (!confirm("Enable C++ exceptions", t.value("exceptions", true)))
                    t["exceptions"] = false;
                else
                    t.erase("exceptions");
                if (!confirm("Enable C++ RTTI", t.value("rtti", true)))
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
        };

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
                if (header_only) {
                    const auto& t = c["targets"].back();
                    const auto header = dir + "/include/" + include_prefix(t) + "/library" + header_extension(c);
                    add_file(c, header, tname, "public");
                    reserve(header, guarded_header(c, header, "namespace " + ns + " {\ninline void initialize() {}\n}\n"));
                } else {
                    const auto path = dir + "/src/" + (library ? "library" : "main") + source_extension(c);
                    add_file(c, path, tname);
                    if (library) {
                        const auto& t = c["targets"].back();
                        const auto header = dir + "/include/" + include_prefix(t) + "/library" + header_extension(c);
                        add_file(c, header, tname, "public");
                        reserve(header,
                                guarded_header(c, header,
                                               "#include <" + include_prefix(t) + "/export" + header_extension(c) +
                                                   ">\n\nnamespace " + ns + " {\n" + export_macro(t) +
                                                   " void initialize();\n}\n"));
                        reserve(path, owned_source_banner() + "#include <" + include_prefix(t) +
                                          "/library" + header_extension(c) + ">\n\nnamespace " + ns +
                                          " {\nvoid initialize() {}\n}\n");
                    } else {
                        reserve(path, owned_source_banner() + "int main() {\n    return 0;\n}\n");
                    }
                }
            }
            update_apps(c);
            select_links(c, names.front(), opts, yes);
            auto& first = find_entry(c["targets"], "name", names.front());
            if (opts.contains("scope") && !header_only)
                for (const auto& link : first.at("links"))
                    first["linkScopes"][link.get<std::string>()] = opts.at("scope");
            apply_target_flags(first);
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
                if (!force && (yes || dry_run)) {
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
                        "Unknown kit dependency: kit '" + dep_kit_links.front().second +
                            "' is still depended on by kit '" + dep_kit_links.front().first +
                            "'; edit its --depends first, or pass --force to unlink and remove anyway");
                }
                for (const auto& [other_t, linked_t] : dep_target_links) {
                    structural_remove_warnings.push_back(
                        "target '" + other_t + "' links '" + linked_t + "' (unlink '" + linked_t + "')");
                }
                for (const auto& dt : dep_tests) {
                    structural_remove_warnings.push_back(
                        "test '" + dt.name + "' targets '" + dt.target + "'" +
                        (dt.runner.empty() ? std::string(" (remove test)")
                                           : " (remove test and runner '" + dt.runner + "')"));
                }
                for (const auto& [other_k, dep_k] : dep_kit_links) {
                    structural_remove_warnings.push_back(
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
                erase_files([&](const Json& f) { return f.at("target") == tname; });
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
            require(!t.value("test", false), "Use edit/remove test to manage a test runner");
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

            const auto renamed = choose(opts, "name", "Target name", name, edit_yes("name"));
            std::string default_ns = old_ns;
            if (library && renamed != name && !yes) {
                const auto proj_ns = c.at("namespace").get<std::string>();
                if (old_root.empty() && old_ns == proj_ns) {
                    std::string cand = identifier(renamed);
                    if (name == proj_ns + "_core" && renamed.size() > 5 && renamed.ends_with("_core")) {
                        cand = identifier(renamed.substr(0, renamed.size() - 5));
                    }
                    if (detail::is_valid_namespace_segment(cand)) default_ns = cand;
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
                    t["kind"] = choose(opts, "type", "Library type", t.at("kind"), edit_yes("type"), {"STATIC", "SHARED"});
                    require(t.at("kind") != "EXECUTABLE",
                            "Library/executable conversion requires moving business entry code; create a new target");
                }
            } else {
                require(!opts.contains("type") || opts.at("type") == "EXECUTABLE",
                        "Executable/library conversion requires a new target");
            }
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
                !opts.contains("defineScope") && !opts.contains("addLink"))
                for (const auto& link : t.at("links"))
                    t["linkScopes"][link.get<std::string>()] = opts.at("scope");
            apply_target_flags(t);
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
            for (const auto& f : old.at("files")) {
                if (f.at("target") != name) continue;
                const auto path = f.at("path").get<std::string>();
                std::string dest = path;
                if (library && (next_inc_prefix != old_inc_prefix || after_root != before_root) &&
                    path.starts_with(before_pub_dir)) {
                    dest = after_pub_dir + path.substr(before_pub_dir.size());
                } else if (after_root != before_root && !before_root.empty() && path.starts_with(before_root)) {
                    dest = after_root + path.substr(before_root.size());
                }
                if (dest != path) move(path, dest);
            }

            if (library) {
                if (next_inc_prefix != old_inc_prefix) {
                    for (const char* stem : {"export", "version"}) {
                        const auto leaf = std::string(stem) + header_extension(c);
                        generated_include_renames.emplace_back(old_inc_prefix + "/" + leaf,
                                                               next_inc_prefix + "/" + leaf);
                    }
                    const auto old_stem = derive_macro_stem(old_inc_prefix);
                    const auto new_stem = derive_macro_stem(next_inc_prefix);
                    if (old_stem != new_stem) {
                        for (const char* suffix : {"_VERSION_MAJOR", "_VERSION_MINOR",
                                                   "_VERSION_PATCH", "_VERSION_STRING"}) {
                            macro_renames.emplace_back(old_stem + suffix, new_stem + suffix);
                        }
                    }
                }
                if (next_export != old_export) {
                    macro_renames.emplace_back(old_export, next_export);
                    macro_renames.emplace_back(old_export + "_STATIC", next_export + "_STATIC");
                }
            }

            t["root"] = next_root;
            t["includePrefix"] = next_inc_prefix;
            t["exportMacro"] = next_export;
            if (next_ns != old_ns) {
                old_class = old_ns;
                new_class = next_ns;
                is_namespace_rename = true;
                t["namespace"] = next_ns;
                for (auto& k : c["kits"]) {
                    const auto ns = k.at("namespace").get<std::string>();
                    if (k.at("target") == name && ns.starts_with(old_class + "::"))
                        k["namespace"] = new_class + ns.substr(old_class.size());
                }
                // Protect sibling targets/kits whose namespaces share `old_class::...` prefix.
                for (const auto& other_t : c.at("targets")) {
                    if (other_t.at("name") == name) continue;
                    const auto ons = other_t.at("namespace").get<std::string>();
                    if (ons.starts_with(old_class + "::")) protected_ns_prefixes.push_back(ons);
                }
                for (const auto& other_k : c.at("kits")) {
                    const auto kns = other_k.at("namespace").get<std::string>();
                    if (kns.starts_with(old_class + "::")) protected_ns_prefixes.push_back(kns);
                }
            }
            const auto final_kind = t.at("kind").get<std::string>();
            if (renamed != name) {
                rename_target(name, renamed);
            }
            if (next_root.empty() && library && final_kind != "INTERFACE") c["libraryType"] = final_kind;
        }
        update_apps(c);
    } else if (entity == "kit") {
        std::vector<std::string> kit_targets;
        if (action == "add") {
            require(!batch || !opts.contains("namespace"),
                    "Cannot use --namespace when adding multiple kits; each kit uses its own default namespace");
            const auto owner = select_target(c, opts, yes);
            const auto visibility = select_visibility(c, owner, opts, yes);
            const auto& t = target_ref(c, owner);
            const auto single_ns = batch
                ? std::string{}
                : choose(opts, "namespace", "Kit C++ namespace",
                         t.at("namespace").get<std::string>() + "::" + identifier(names.front()), yes);
            const bool header_only_target = t.at("kind") == "INTERFACE";
            const bool templated = header_only_target ? true :
                opts.contains("template") ? opts.at("template").get<bool>() :
                (!yes && confirm("Template kit (header only; no implementation file)", false));
            for (const auto& kname : names) {
                const auto ns = batch
                    ? t.at("namespace").get<std::string>() + "::" + identifier(kname)
                    : single_ns;
                c["kits"].push_back({{"name", kname},
                                     {"target", owner},
                                     {"visibility", visibility},
                                     {"namespace", ns},
                                     {"template", templated},
                                     {"depends", Json::array()}});
                const auto path = file_base(t, visibility, kname) + "kit" + header_extension(c);
                add_file(c, path, owner, visibility, kname);
                reserve(path, guarded_header(c, path, "namespace " + ns + " {\n}\n"));
                if (!templated) {
                    const auto source = prefix(t) + "src/" + kname + "/kit" + source_extension(c);
                    const auto include = fs::path(path).lexically_relative(fs::path(source).parent_path()).generic_string();
                    add_file(c, source, owner, visibility, kname);
                    reserve(source, owned_source_banner() + "#include \"" + include + "\"\n\nnamespace " + ns + " {\n}\n");
                }
                kit_targets.push_back(kname);
            }
        } else if (action == "remove") {
            const bool force = opts.value("force", false);
            std::set<std::string> removing_kits(names.begin(), names.end());
            for (const auto& kname : names) {
                (void)find_entry(c["kits"], "name", kname);
            }
            std::vector<std::pair<std::string, std::string>> dep_kit_links;
            for (const auto& k : c.at("kits")) {
                const auto oname = k.at("name").get<std::string>();
                if (removing_kits.contains(oname)) continue;
                for (const auto& dk : k.at("depends")) {
                    const auto dk_name = dk.get<std::string>();
                    if (removing_kits.contains(dk_name))
                        dep_kit_links.emplace_back(oname, dk_name);
                }
            }
            if (!dep_kit_links.empty()) {
                if (!force && (yes || dry_run)) {
                    throw CmintError(
                        ErrorCode::Conflict,
                        "Unknown kit dependency: kit '" + dep_kit_links.front().second +
                            "' is still depended on by kit '" + dep_kit_links.front().first +
                            "'; edit its --depends first, or pass --force to unlink and remove anyway");
                }
                for (const auto& [other_k, dep_k] : dep_kit_links) {
                    structural_remove_warnings.push_back(
                        "kit '" + other_k + "' depends on kit '" + dep_k + "' (unlink '" + dep_k + "')");
                }
                for (auto& k : c["kits"]) {
                    if (removing_kits.contains(k.at("name").get<std::string>())) continue;
                    auto& deps = k["depends"];
                    deps.erase(std::remove_if(deps.begin(), deps.end(), [&](const Json& dk) {
                        return removing_kits.contains(dk.get<std::string>());
                    }), deps.end());
                }
            }
            for (const auto& kname : names) {
                erase_files([&](const Json& f) { return f.at("kit") == kname; });
                for (const auto* group : {"kits", "classes"}) {
                    auto& entries = c[group];
                    const auto key = std::string(group) == "kits" ? "name" : "kit";
                    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                                 [&](const Json& e) { return e.at(key) == kname; }),
                                  entries.end());
                }
            }
        } else {
            auto& kit = find_entry(c["kits"], "name", name);
            const auto owner = kit.at("target").get<std::string>();
            const auto& t = target_ref(c, owner);
            const auto old_kit_ns = kit.at("namespace").get<std::string>();
            const auto renamed = choose(opts, "name", "Kit name", name, edit_yes("name"));
            kit_targets.push_back(renamed);
            std::string default_kit_ns = old_kit_ns;
            if (renamed != name && !yes) {
                const auto owner_ns = t.at("namespace").get<std::string>();
                if (old_kit_ns == owner_ns + "::" + identifier(name)) {
                    const auto cand = identifier(renamed);
                    if (detail::is_valid_namespace_segment(cand)) default_kit_ns = owner_ns + "::" + cand;
                }
            }
            const bool kit_ns_yes = yes || (!opts.empty() && !opts.contains("namespace") && renamed == name);
            const auto next_ns = choose(opts, "namespace", "Kit C++ namespace", default_kit_ns, kit_ns_yes);
            if (next_ns != old_kit_ns) {
                old_class = old_kit_ns;
                new_class = next_ns;
                is_namespace_rename = true;
                kit["namespace"] = next_ns;
                for (const auto& other_t : c.at("targets")) {
                    const auto ons = other_t.at("namespace").get<std::string>();
                    if (ons.starts_with(old_class + "::")) protected_ns_prefixes.push_back(ons);
                }
                for (const auto& other_k : c.at("kits")) {
                    if (other_k.at("name") == name) continue;
                    const auto kns = other_k.at("namespace").get<std::string>();
                    if (kns.starts_with(old_class + "::")) protected_ns_prefixes.push_back(kns);
                }
            }
            const auto visibility = select_visibility(c, owner, opts, edit_yes("visibility"), kit.at("visibility"));
            const auto before = file_base(t, kit.at("visibility"), name);
            const auto after = file_base(t, visibility, renamed);
            kit["name"] = renamed;
            kit["visibility"] = visibility;
            if (t.at("kind") == "INTERFACE") {
                kit["template"] = true;
            } else if (opts.contains("template")) {
                kit["template"] = opts.at("template").get<bool>();
            } else if (!yes && opts.empty()) {
                kit["template"] = confirm("Template kit (new classes default to templates)",
                                          kit.value("template", false));
            }
            for (auto& f : c["files"]) {
                if (f.at("kit") != name) continue;
                const auto p = f.at("path").get<std::string>();
                f["kit"] = renamed;
                f["visibility"] = visibility;
                if (p.starts_with(before)) {
                    move(p, after + p.substr(before.size()));
                } else {
                    const auto from = prefix(t) + "src/" + name + "/";
                    if (p.starts_with(from))
                        move(p, prefix(t) + "src/" + renamed + "/" + p.substr(from.size()));
                }
            }
            for (auto& cls : c["classes"])
                if (cls.at("kit") == name) {
                    cls["kit"] = renamed;
                    cls["visibility"] = visibility;
                }
            for (auto& other : c["kits"])
                for (auto& dependency : other["depends"])
                    if (dependency == name) dependency = renamed;
        }
        if (action != "remove") {
            const auto& first_kit_name = kit_targets.front();
            auto& kit = find_entry(c["kits"], "name", first_kit_name);
            const bool want_depends = (action == "add") ? (opts.contains("depends") || !yes)
                                                        : (opts.contains("depends") || (!yes && opts.empty()));
            if (want_depends) {
                validate_config(c);
                std::set<std::string> self_kits(kit_targets.begin(), kit_targets.end());
                std::vector<std::string> choices{"-"};
                for (const auto& other : c.at("kits"))
                    if (!self_kits.contains(other.at("name").get<std::string>()) &&
                        (other.at("target") == kit.at("target") || other.at("visibility") == "public"))
                        choices.push_back(other.at("name"));
                const auto apply = [&](Json& next, const std::string& text) {
                    for (const auto& kit_name : kit_targets) {
                        auto& selected = find_entry(next["kits"], "name", kit_name);
                        selected["depends"] = text == "-" ? Json::array() : Json(split(text, ','));
                        for (const auto& dep : selected.at("depends")) {
                            const auto& other = find_entry(next["kits"], "name", dep);
                            if (other.at("target") != selected.at("target")) {
                                auto& owner = find_entry(next["targets"], "name", selected.at("target"));
                                if (std::find(owner["links"].begin(), owner["links"].end(), other.at("target")) ==
                                    owner["links"].end()) {
                                    owner["links"].push_back(other.at("target"));
                                    if (owner.at("kind") != "INTERFACE") {
                                        owner["linkScopes"][other.at("target").get<std::string>()] =
                                            selected.at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                                    }
                                }
                            }
                        }
                    }
                };
                const auto chosen = choose(opts, "depends", "Kit dependencies", joined(kit.at("depends")),
                                           yes, choices, [&](const std::string& text) {
                                               auto next = c;
                                               apply(next, text);
                                               validate_config(next);
                                           }, true);
                apply(c, chosen);
            }
        }
    } else if (entity == "class") {
        if (action == "add") {
            const auto kit_name = select_kit(c, opts, yes);
            const auto kit = kit_name == "-" ? "" : kit_name;
            auto owner = std::string();
            auto visibility = std::string();
            bool kit_templated = false;
            if (!kit.empty()) {
                const auto& k = find_entry(c["kits"], "name", kit);
                owner = k.at("target");
                visibility = k.at("visibility");
                kit_templated = k.value("template", false);
                require(!opts.contains("target") || opts.at("target") == owner,
                        "Class target must match its kit");
                require(!opts.contains("visibility") || opts.at("visibility") == visibility,
                        "Class visibility must match its kit");
            } else {
                owner = select_target(c, opts, yes);
                visibility = select_visibility(c, owner, opts, yes);
            }
            const auto& t = target_ref(c, owner);
            const bool templated = t.at("kind") == "INTERFACE"
                ? true
                : template_choice(opts, yes, kit_templated);
            std::string tparams = "typename T";
            bool split_tpp = false;
            if (templated) {
                tparams = normalize_template_params(
                    choose(opts, "templateParams", "Template parameters (inside template <...>)",
                           "typename T", yes, {}, [](const std::string& v) { (void)normalize_template_params(v); }));
                split_tpp = opts.contains("splitTemplate")
                    ? opts.at("splitTemplate").get<bool>()
                    : (!yes && confirm("Split template implementation into a separate .tpp file", false));
            } else {
                require(!opts.contains("splitTemplate") || !opts.at("splitTemplate").get<bool>(),
                        "--split-template requires a template class (--template)");
                require(!opts.contains("templateParams"),
                        "--template-params requires a template class (--template)");
            }
            const auto ns = kit.empty() ? t.at("namespace").get<std::string>()
                                        : find_entry(c["kits"], "name", kit).at("namespace").get<std::string>();
            for (const auto& cls_name : names) {
                const auto base = snake(cls_name);
                const auto header = file_base(t, visibility, kit) + base + header_extension(c);
                const auto source = templated
                    ? (split_tpp ? file_base(t, visibility, kit) + base + ".tpp" : std::string())
                    : prefix(t) + "src/" + (kit.empty() ? "" : kit + "/") + base + source_extension(c);
                std::string content;
                if (visibility == "public" && !templated)
                    content += "#include <" + include_prefix(t) + "/export" + header_extension(c) + ">\n\n";
                content += "namespace " + ns + " {\n";
                if (templated) content += "template <" + tparams + ">\n";
                content += "class " + (visibility == "public" && !templated ? export_macro(t) + " " : "") + cls_name +
                           " {\npublic:\n    ";
                content += cls_name + "()" + (templated && !split_tpp ? " = default;" : ";") + "\n};\n}\n";
                if (templated && split_tpp)
                    content += "\n#include \"" + base + ".tpp\"\n";
                add_file(c, header, owner, visibility, kit);
                reserve(header, guarded_header(c, header, content));
                if (!templated) {
                    add_file(c, source, owner, visibility, kit);
                    const auto include =
                        visibility == "public"
                            ? include_prefix(t) + "/" + (kit.empty() ? "" : kit + "/") + base + header_extension(c)
                            : fs::path(header)
                                  .lexically_relative(fs::path(source).parent_path())
                                  .generic_string();
                    reserve(source, owned_source_banner() + "#include " + (visibility == "public" ? "<" : "\"") +
                                        include + (visibility == "public" ? ">\n\n" : "\"\n\n") + "namespace " +
                                        ns + " {\n" + cls_name + "::" + cls_name + "() = default;\n}\n");
                } else if (split_tpp) {
                    add_file(c, source, owner, visibility, kit);
                    const auto targs = template_arg_list(tparams);
                    const auto out_tparams = strip_template_defaults_for_out_of_line(tparams);
                    const std::string tpp_body =
                        "namespace " + ns + " {\n"
                        "template <" + out_tparams + ">\n" +
                        cls_name + "<" + targs + ">::" + cls_name + "() = default;\n}\n";
                    reserve(source, guarded_header(c, source, tpp_body));
                }
                Json cls_entry = {{"name", cls_name},
                                  {"target", owner},
                                  {"kit", kit},
                                  {"visibility", visibility},
                                  {"template", templated},
                                  {"header", header},
                                  {"source", source}};
                if (templated) {
                    cls_entry["templateParams"] = tparams;
                    if (split_tpp) cls_entry["splitTemplate"] = true;
                }
                c["classes"].push_back(std::move(cls_entry));
            }
        } else if (action == "remove") {
            for (const auto& cls_name : names) {
                auto& cls = find_entry(c["classes"], "name", cls_name);
                const auto header = cls.at("header").get<std::string>(),
                           source = cls.at("source").get<std::string>();
                erase_files([&](const Json& f) { return f.at("path") == header || f.at("path") == source; });
                auto& classes = c["classes"];
                classes.erase(std::remove_if(classes.begin(), classes.end(),
                                             [&](const Json& e) { return e.at("name") == cls_name; }),
                              classes.end());
            }
        } else {
            auto& cls = find_entry(c["classes"], "name", name);
            const auto renamed = choose(opts, "name", "New class name", name, edit_yes("name"));
            const auto owner = cls.at("target").get<std::string>();
            const auto kit = cls.at("kit").get<std::string>();
            const auto visibility = cls.at("visibility").get<std::string>();
            const auto& t = target_ref(c, owner);
            const bool was_template = cls.at("template").get<bool>();
            bool want_template = was_template;
            if (opts.contains("template")) {
                want_template = opts.at("template").get<bool>();
            } else if (!yes && opts.empty() && t.at("kind") != "INTERFACE") {
                want_template = confirm("Template class (header only)", was_template);
            }
            if (t.at("kind") == "INTERFACE")
                require(want_template, "INTERFACE library classes must be templates");
            if (!want_template) {
                require(!opts.contains("splitTemplate") || !opts.at("splitTemplate").get<bool>(),
                        "--split-template requires a template class (--template)");
                require(!opts.contains("templateParams"),
                        "--template-params requires a template class (--template)");
            }

            const auto orig_header = cls.at("header").get<std::string>();
            const auto orig_source = cls.at("source").get<std::string>();
            const auto ns = kit.empty() ? t.at("namespace").get<std::string>()
                                        : find_entry(c["kits"], "name", kit).at("namespace").get<std::string>();
            const auto base = snake(name);

            auto append_tpp_include = [](std::string& htext, const std::string& inc_line) {
                const auto mask = rename_identifier(htext, "", "", true);
                static const std::regex pragma_re(R"((?:^|\n)[ \t]*#[ \t]*pragma[ \t]+once\b)");
                if (!std::regex_search(mask, pragma_re)) {
                    const auto endif_pos = htext.rfind("#endif");
                    if (endif_pos != std::string::npos) {
                        htext.insert(endif_pos, "\n" + inc_line + "\n");
                        return;
                    }
                }
                if (!htext.empty() && htext.back() != '\n') htext += '\n';
                htext += "\n" + inc_line;
            };

            if (want_template != was_template) {
                require(fs::is_regular_file(project_path(root, orig_header)),
                        "Registered file missing: " + orig_header, ErrorCode::NotFound);
                auto htext = read_text(project_path(root, orig_header));
                expected_sources[orig_header] = htext;
                if (want_template) {
                    const auto tparams = normalize_template_params(
                        choose(opts, "templateParams", "Template parameters (inside template <...>)",
                               cls.value("templateParams", std::string("typename T")), yes, {},
                               [](const std::string& v) { (void)normalize_template_params(v); }));
                    const bool split_tpp = opts.contains("splitTemplate")
                        ? opts.at("splitTemplate").get<bool>()
                        : (!yes && confirm("Split template implementation into a separate .tpp file", false));
                    if (!orig_source.empty()) {
                        erase_files([&](const Json& f) { return f.at("path") == orig_source; });
                    }
                    if (visibility == "public") {
                        htext = change_class_export(htext, cls, t, false, header_extension(c));
                    }
                    const auto mask = rename_identifier(htext, "", "", true);
                    const std::regex cls_re("\\bclass\\s+" + name + "\\b");
                    std::smatch m;
                    if (std::regex_search(mask, m, cls_re)) {
                        htext.insert(static_cast<std::size_t>(m.position()), "template <" + tparams + ">\n");
                    }
                    cls["template"] = true;
                    cls["templateParams"] = tparams;
                    if (split_tpp) {
                        const auto tpp = file_base(t, visibility, kit) + base + ".tpp";
                        add_file(c, tpp, owner, visibility, kit);
                        const auto targs = template_arg_list(tparams);
                        const auto out_tparams = strip_template_defaults_for_out_of_line(tparams);
                        const std::string tpp_body =
                            "namespace " + ns + " {\n"
                            "template <" + out_tparams + ">\n" +
                            name + "<" + targs + ">::" + name + "() = default;\n}\n";
                        reserve(tpp, guarded_header(c, tpp, tpp_body));
                        append_tpp_include(htext, "#include \"" + base + ".tpp\"\n");
                        cls["source"] = tpp;
                        cls["splitTemplate"] = true;
                    } else {
                        cls["source"] = "";
                        cls.erase("splitTemplate");
                    }
                    changes[orig_header] = htext;
                } else {
                    // Template -> non-template conversion.
                    if (!orig_source.empty()) {
                        const auto tpp_leaf = fs::path(orig_source).filename().generic_string();
                        const std::regex tpp_inc_re(
                            R"([ \t]*#[ \t]*include[ \t]*["<][^">]*)" + tpp_leaf + R"([">][ \t]*\r?\n?)");
                        htext = std::regex_replace(htext, tpp_inc_re, "");
                        erase_files([&](const Json& f) { return f.at("path") == orig_source; });
                    }
                    htext = strip_preceding_template_head(htext, name);
                    if (visibility == "public") {
                        htext = change_class_export(htext, cls, t, true, header_extension(c));
                    }
                    const auto new_src = prefix(t) + "src/" + (kit.empty() ? "" : kit + "/") + base + source_extension(c);
                    add_file(c, new_src, owner, visibility, kit);
                    const auto include =
                        visibility == "public"
                            ? include_prefix(t) + "/" + (kit.empty() ? "" : kit + "/") + base + header_extension(c)
                            : fs::path(orig_header)
                                  .lexically_relative(fs::path(new_src).parent_path())
                                  .generic_string();
                    reserve(new_src, owned_source_banner() + "#include " + (visibility == "public" ? "<" : "\"") +
                                         include + (visibility == "public" ? ">\n\n" : "\"\n\n") + "namespace " +
                                         ns + " {\n" + name + "::" + name + "() = default;\n}\n");
                    cls["template"] = false;
                    cls["source"] = new_src;
                    cls.erase("templateParams");
                    cls.erase("splitTemplate");
                    changes[orig_header] = htext;
                }
            } else if (want_template && (opts.contains("templateParams") || opts.contains("splitTemplate"))) {
                // Update templateParams and/or splitTemplate on an already-template class.
                require(fs::is_regular_file(project_path(root, orig_header)),
                        "Registered file missing: " + orig_header, ErrorCode::NotFound);
                auto htext = read_text(project_path(root, orig_header));
                expected_sources[orig_header] = htext;
                const auto old_tparams = cls.value("templateParams", std::string("typename T"));
                const auto tparams = opts.contains("templateParams")
                    ? normalize_template_params(opts.at("templateParams").get<std::string>())
                    : old_tparams;
                const bool was_split = !orig_source.empty();
                const bool split_tpp = opts.contains("splitTemplate")
                    ? opts.at("splitTemplate").get<bool>()
                    : was_split;
                if (tparams != old_tparams) {
                    htext = replace_preceding_template_head(htext, name, tparams);
                    cls["templateParams"] = tparams;
                }
                if (!was_split && split_tpp) {
                    const auto tpp = file_base(t, visibility, kit) + base + ".tpp";
                    add_file(c, tpp, owner, visibility, kit);
                    const auto targs = template_arg_list(tparams);
                    const auto out_tparams = strip_template_defaults_for_out_of_line(tparams);
                    const std::string tpp_body =
                        "namespace " + ns + " {\n"
                        "template <" + out_tparams + ">\n" +
                        name + "<" + targs + ">::" + name + "() = default;\n}\n";
                    reserve(tpp, guarded_header(c, tpp, tpp_body));
                    append_tpp_include(htext, "#include \"" + base + ".tpp\"\n");
                    cls["source"] = tpp;
                    cls["splitTemplate"] = true;
                } else if (was_split && !split_tpp) {
                    const auto tpp_leaf = fs::path(orig_source).filename().generic_string();
                    const std::regex tpp_inc_re(
                        R"([ \t]*#[ \t]*include[ \t]*["<][^">]*)" + tpp_leaf + R"([">][ \t]*\r?\n?)");
                    htext = std::regex_replace(htext, tpp_inc_re, "");
                    erase_files([&](const Json& f) { return f.at("path") == orig_source; });
                    cls["source"] = "";
                    cls.erase("splitTemplate");
                } else if (was_split && split_tpp && tparams != old_tparams &&
                           fs::is_regular_file(project_path(root, orig_source))) {
                    auto stext = read_text(project_path(root, orig_source));
                    expected_sources[orig_source] = stext;
                    const auto old_out = strip_template_defaults_for_out_of_line(old_tparams);
                    const auto new_out = strip_template_defaults_for_out_of_line(tparams);
                    const auto old_head = "template <" + old_out + ">";
                    const auto new_head = "template <" + new_out + ">";
                    for (std::size_t p = 0; (p = stext.find(old_head, p)) != std::string::npos;) {
                        stext.replace(p, old_head.size(), new_head);
                        p += new_head.size();
                    }
                    const auto old_qual = name + "<" + template_arg_list(old_tparams) + ">::";
                    const auto new_qual = name + "<" + template_arg_list(tparams) + ">::";
                    for (std::size_t p = 0; (p = stext.find(old_qual, p)) != std::string::npos;) {
                        stext.replace(p, old_qual.size(), new_qual);
                        p += new_qual.size();
                    }
                    changes[orig_source] = stext;
                }
                changes[orig_header] = htext;
            }
            if (renamed != name) {
                old_class = name;
                new_class = renamed;
                cls["name"] = renamed;
                const auto header = cls.at("header").get<std::string>(),
                           source = cls.at("source").get<std::string>();
                move(header, (fs::path(header).parent_path() /
                              (snake(renamed) + fs::path(header).extension().string()))
                                 .generic_string());
                if (!source.empty())
                    move(source, (fs::path(source).parent_path() /
                                  (snake(renamed) + fs::path(source).extension().string()))
                                     .generic_string());
            }
        }
    } else if (entity == "file") {
        if (action == "add") {
            auto filenames = names;
            if (filenames.empty()) {
                const auto raw = choose(opts, "filename",
                                        "Filename(s) or part of an existing filename (comma-separated for batch)",
                                        "", yes);
                filenames = expand_batch_names({raw});
            }
            require(!filenames.empty(), "Supply a filename with --yes, or omit --yes to enter one");
            auto owner = std::string(), visibility = std::string();
            const auto kit_name = select_kit(c, opts, yes);
            const auto kit = kit_name == "-" ? "" : kit_name;
            if (!kit.empty()) {
                const auto& k = find_entry(c["kits"], "name", kit);
                owner = k.at("target");
                visibility = k.at("visibility");
                require(!opts.contains("target") || opts.at("target") == owner,
                        "File target must match its kit");
                require(!opts.contains("visibility") || opts.at("visibility") == visibility,
                        "File visibility must match its kit");
            } else {
                owner = select_target(c, opts, yes);
                visibility = select_visibility(c, owner, opts, yes);
            }
            const auto& t = target_ref(c, owner);
            std::set<std::string> registered_lower;
            for (const auto& existing_f : c.at("files")) {
                registered_lower.insert(to_lower_copy(existing_f.at("path").get<std::string>()));
            }
            for (auto filename : filenames) {
                if (filename.find_first_of("/\\") == std::string::npos) {
                    auto candidates = source_files(root, t);
                    // Only discover untracked disk files; never hijack already-registered files.
                    std::erase_if(candidates, [&](const std::string& cand) {
                        return registered_lower.contains(to_lower_copy(cand));
                    });
                    if (!kit.empty()) {
                        std::erase_if(candidates, [&](const std::string& path) {
                            return !path.starts_with(file_base(t, visibility, kit)) &&
                                   !path.starts_with(prefix(t) + "src/" + kit + "/");
                        });
                    } else {
                        const auto inc_dir = prefix(t) + "include/";
                        std::erase_if(candidates, [&](const std::string& path) {
                            if (visibility == "public" && !implementation(path))
                                return !path.starts_with(inc_dir);
                            return path.starts_with(inc_dir);
                        });
                    }
                    std::vector<std::string> matches;
                    if (!fs::path(filename).extension().empty()) {
                        const auto target_leaf = to_lower_copy(filename);
                        for (const auto& cand : candidates) {
                            if (to_lower_copy(fs::path(cand).filename().string()) == target_leaf)
                                matches.push_back(cand);
                        }
                    } else {
                        matches = matching(candidates, filename, true);
                    }
                    if (matches.size() == 1) {
                        filename = matches.front();
                    } else if (matches.size() > 1) {
                        require(!yes, "Ambiguous filename: " + filename + ". Omit --yes to select a match.");
                        filename = pick(matches, "Select an existing source file");
                    }
                }
                filename = normalize_source_path(filename);
                const auto path = filename.find('/') != std::string::npos
                    ? filename
                    : (implementation(filename)
                           ? prefix(t) + "src/" + (kit.empty() ? "" : kit + "/")
                           : file_base(t, visibility, kit)) + filename;
                add_file(c, path, owner, visibility, kit);
                registered_lower.insert(to_lower_copy(path));
                if (!fs::exists(project_path(root, path)))
                    reserve(path, implementation(path) ? owned_source_banner() : guarded_header(c, path, ""));
            }
        } else if (action == "remove") {
            const auto paths = resolve_files(c, names, yes);
            for (const auto& path : paths) {
                (void)find_entry(c["files"], "path", path);
                for (const auto& cls : c.at("classes"))
                    require(cls.at("header") != path && cls.at("source") != path,
                            "Use remove class to remove a class's files together");
                erase_files([&](const Json& f) { return f.at("path") == path; });
            }
        } else {
            const auto path = resolve_file(c, name, yes);
            (void)find_entry(c["files"], "path", path);
            const auto new_name = normalize_source_path(choose(opts, "name", "New filename (same directory)",
                                                               fs::path(path).filename().generic_string(), yes));
            const auto destination_path = new_name.find('/') == std::string::npos
                ? (fs::path(path).parent_path() / new_name).generic_string()
                : new_name;
            require(implementation(path) == implementation(destination_path),
                    "Keep the header/implementation role when renaming");
            move(path, destination_path);
        }
    } else {
        throw CmintError(ErrorCode::ValidationError, "Unknown structure entity: " + entity);
    }

    validate_config(c);
    bool confirmed_remove = false;
    if (action == "remove") {
        const bool force = opts.value("force", false);
        std::map<std::string, std::string> deleted;
        for (const auto& [path, content] : changes)
            if (!content) deleted[path] = path + ".removed";
        std::vector<IncludeReference> refs;
        for (const auto& f : old.at("files")) {
            const auto path = f.at("path").get<std::string>();
            if (deleted.contains(path) || !fs::exists(project_path(root, path))) continue;
            const auto content = read_text(project_path(root, path));
            expected_sources[path] = content;
            auto file_refs = find_removed_include_references(old, f, path, content, deleted);
            refs.insert(refs.end(), file_refs.begin(), file_refs.end());
        }
        if (!structural_remove_warnings.empty() || !refs.empty()) {
            if (force) {
                if (!structural_remove_warnings.empty()) {
                    std::cout << "Warning: Automatically cleaned up project dependencies on removed item(s):\n";
                    for (const auto& w : structural_remove_warnings)
                        std::cout << "  - " << w << '\n';
                }
                if (!refs.empty()) {
                    std::cout << "Warning: The following source files still include file(s) being removed "
                                 "(update them manually):\n";
                    for (const auto& r : refs) {
                        std::cout << "  - " << r.source_path << ':' << r.line_number << ": "
                                  << r.directive << " -> " << r.removed_path << '\n';
                    }
                }
            } else if (!yes && !dry_run) {
                if (!structural_remove_warnings.empty()) {
                    std::cout << "Warning: Item(s) being removed are still referenced in project dependencies:\n";
                    for (const auto& w : structural_remove_warnings)
                        std::cout << "  - " << w << '\n';
                }
                if (!refs.empty()) {
                    std::cout << "Warning: The following source files still include file(s) being removed:\n";
                    for (const auto& r : refs) {
                        std::cout << "  - " << r.source_path << ':' << r.line_number << ": "
                                  << r.directive << " -> " << r.removed_path << '\n';
                    }
                }
                for (const auto& [p, text] : changes)
                    if (!text) std::cout << "remove " << p << '\n';
                const std::string confirm_msg = (!structural_remove_warnings.empty() && !refs.empty())
                    ? "Force remove anyway and clean up dependencies (update #include references manually)"
                    : !structural_remove_warnings.empty()
                        ? "Force remove anyway and automatically clean up these dependencies"
                        : "Force remove these files anyway (you will need to update those #include references manually)";
                if (!confirm(confirm_msg, false))
                    throw InputCancelled("Cancelled; project unchanged");
                confirmed_remove = true;
            } else if (!refs.empty()) {
                throw CmintError(ErrorCode::Conflict, format_removed_include_references(refs));
            }
        }
    }

    if (!moves.empty() || !old_class.empty() || !macro_renames.empty() || !generated_include_renames.empty()) {
        for (const auto& f : old.at("files")) {
            const auto path = f.at("path").get<std::string>();
            if (changes.contains(path) && !changes.at(path).has_value()) continue;
            const auto disk_file = project_path(root, path);
            require(fs::is_regular_file(disk_file), "Registered file missing: " + path, ErrorCode::NotFound);
            const auto disk_original = read_text(disk_file);
            expected_sources[path] = disk_original;
            const auto base_text = (changes.contains(path) && changes.at(path).has_value())
                ? *changes.at(path)
                : disk_original;
            const auto next_path = moves.contains(path) ? moves.at(path) : path;
            auto text = rewrite_includes(old, c, f, next_path, base_text, moves);
            text = rewrite_generated_includes(text, generated_include_renames);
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
                changes[path] = std::nullopt;
            }
            for (const auto& [old_m, new_m] : macro_renames) {
                text = rename_identifier(text, old_m, new_m);
            }
            if (!old_class.empty()) {
                text = rename_identifier(text, old_class, new_class, false, protected_ns_prefixes, is_namespace_rename);
            }
            if (next_path != path || text != disk_original) changes[next_path] = text;
        }
        // Handle newly created files in this transaction that were also moved or need class renaming.
        for (const auto& [from, to] : moves) {
            const bool in_old = std::any_of(old.at("files").begin(), old.at("files").end(),
                                            [&](const Json& f) { return f.at("path") == from; });
            if (in_old || !changes.contains(from) || !changes.at(from).has_value()) continue;
            auto text = *changes.at(from);
            const auto cur_it = std::find_if(c.at("files").begin(), c.at("files").end(),
                                             [&](const Json& f) { return f.at("path") == to; });
            if (cur_it != c.at("files").end()) {
                Json synth_file = *cur_it;
                synth_file["path"] = from;
                text = rewrite_includes(old, c, synth_file, to, text, moves);
            }
            text = rewrite_generated_includes(text, generated_include_renames);
            const auto old_guard = source_guard(from), new_guard = source_guard(to);
            text = rename_identifier(text, old_guard, new_guard);
            const auto comment = "#endif // " + old_guard;
            const auto pos = text.find(comment);
            if (pos != std::string::npos) text.replace(pos, comment.size(), "#endif // " + new_guard);
            for (const auto& [old_m, new_m] : macro_renames) {
                text = rename_identifier(text, old_m, new_m);
            }
            if (!old_class.empty()) {
                text = rename_identifier(text, old_class, new_class, false, protected_ns_prefixes, is_namespace_rename);
            }
            changes.erase(from);
            expected_sources.erase(from);
            changes[to] = text;
            if (!expected_sources.contains(to)) expected_sources[to] = std::nullopt;
        }
    }

    if (action == "remove" && !yes && !dry_run && !confirmed_remove) {
        for (const auto& [p, text] : changes)
            if (!text) std::cout << "remove " << p << '\n';
        if (!confirm("Delete these business files and update the project", false))
            throw InputCancelled("Cancelled; project unchanged");
    }
    return {std::move(c), std::move(changes), std::move(expected_sources)};
}

} // namespace

void structure_command(const fs::path& destination, const std::string& action, const std::string& entity,
                       const std::vector<std::string>& requested_names, const Json& options, bool yes,
                       bool dry_run) {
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
    const bool initial_force = options.value("force", false);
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
                std::vector<std::string> choices;
                for (const auto& entry : old.value(group, Json::array())) {
                    if (group == std::string("targets")) {
                        if (entry.value("test", false)) continue;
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
            std::cout << "  Error: " << error.what()
                      << "\n  Re-enter this operation's choices; q cancels. No changes were written.\n";
            names.clear();
            opts = Json::object();
            if (initial_force) opts["force"] = true;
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
