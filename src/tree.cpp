#include "cmint/scaffold.hpp"
#include "deps_internal.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cmint {
namespace {
using namespace deps_detail;
using detail::find_kit;
using detail::find_target;
using detail::join_json_csv;
using detail::require;

std::string resolve_single_match(const std::vector<std::string>& items, const std::string& query,
                                 const std::string& kind_label, bool yes) {
    require(!items.empty(), "No " + kind_label + "s in this project.");
    const auto exact = std::find(items.begin(), items.end(), query);
    if (exact != items.end()) return *exact;
    const auto matches = matching(items, query, true);
    if (matches.size() == 1) return matches.front();
    if (yes) {
        require(!matches.empty(), "Unknown " + kind_label + ": " + query);
        throw std::runtime_error("Ambiguous " + kind_label + ": " + query + ". Omit --yes to select interactively.");
    }
    return pick(items, "Select " + kind_label + " to inspect", query);
}

std::vector<std::string> direct_registered_includes(const fs::path& root, const Json& config, const Json& file) {
    std::vector<std::string> found;
    const auto rel = file.at("path").get<std::string>();
    const auto full = project_path(root, rel);
    if (!fs::is_regular_file(full)) return found;
    const auto text = read_text(full);
    const auto* owner = find_target(config, file.at("target").get<std::string>());
    std::vector<std::string> search_roots;
    if (owner) {
        const auto r = owner->at("root").get<std::string>();
        const auto base = r.empty() ? std::string("") : r + "/";
        search_roots.push_back(base + "include");
        search_roots.push_back(base + "src");
        search_roots.push_back(base + "src/internal");
        std::set<std::string> seen_targets;
        std::function<void(const Json&)> add_linked = [&](const Json& t) {
            for (const auto& link : t.at("links")) {
                const auto lname = link.get<std::string>();
                if (!seen_targets.insert(lname).second) continue;
                if (const auto* dep_t = find_target(config, lname)) {
                    const auto dr = dep_t->at("root").get<std::string>();
                    search_roots.push_back((dr.empty() ? "" : dr + "/") + "include");
                    add_linked(*dep_t);
                }
            }
        };
        add_linked(*owner);
    }
    static const std::regex directive(R"(^[ \t]*#[ \t]*include[ \t]*([<"])([^">]+)[">])");
    std::istringstream in(text);
    std::string line;
    std::set<std::string> dedup;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::smatch match;
        if (!std::regex_search(line, match, directive)) continue;
        std::vector<std::string> candidates;
        if (match[1] == "\"")
            candidates.push_back((fs::path(rel).parent_path() / match[2].str()).lexically_normal().generic_string());
        for (const auto& sr : search_roots)
            candidates.push_back((fs::path(sr) / match[2].str()).lexically_normal().generic_string());
        for (const auto& cand : candidates) {
            auto it = std::find_if(config.at("files").begin(), config.at("files").end(),
                                   [&](const Json& f) { return f.at("path") == cand; });
            if (it == config.at("files").end()) {
                const auto cand_lower = detail::to_lower_copy(cand);
                it = std::find_if(config.at("files").begin(), config.at("files").end(),
                                  [&](const Json& f) {
                                      return detail::to_lower_copy(f.at("path").get<std::string>()) == cand_lower;
                                  });
            }
            if (it != config.at("files").end()) {
                const auto resolved_path = it->at("path").get<std::string>();
                if (dedup.insert(resolved_path).second) found.push_back(resolved_path);
                break;
            }
        }
    }
    return found;
}

void write_diagram_file(const fs::path& output_path, const std::string& content) {
    const auto abs_out = fs::absolute(output_path).lexically_normal();
    if (abs_out.has_parent_path()) fs::create_directories(abs_out.parent_path());
    std::ofstream out(abs_out, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot write dependency map: " + abs_out.string());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out) throw std::runtime_error("Failed writing dependency map: " + abs_out.string());
}

struct JsonModeGuard {
    bool previous;
    explicit JsonModeGuard(bool enable) : previous(is_json_mode()) {
        if (enable) set_json_mode(true);
    }
    ~JsonModeGuard() { set_json_mode(previous); }
};
} // namespace

void tree_command(const fs::path& input_root, const Json& options) {
    const bool tree_files = options.value("files", false);
    const bool tree_json = options.value("json", false);
    JsonModeGuard json_guard(tree_json);

    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    const bool yes = options.value("yes", false);
    const auto focus_target_q = options.value("target", "");
    const auto focus_kit_q = options.value("kit", "");
    const auto focus_file_q = options.value("file", "");
    const auto explicit_output = options.value("output", "");
    const bool has_explicit_limit = options.contains("maxLines");
    const int max_lines = options.value("maxLines", 40);

    const int focus_count = (!focus_target_q.empty() ? 1 : 0) +
                            (!focus_kit_q.empty() ? 1 : 0) +
                            (!focus_file_q.empty() ? 1 : 0);
    require(focus_count <= 1, "Specify at most one of --target, --kit, or --file");

    std::set<std::string> visible_targets;
    std::set<std::string> visible_kits;
    std::optional<std::string> focused_file_path;
    std::string focus_label;
    std::string default_dump_name = config.at("name").get<std::string>() + "-depmap.txt";

    auto collect_target_closure = [&](const std::string& start_target) {
        std::function<void(const std::string&)> dfs = [&](const std::string& tname) {
            if (!visible_targets.insert(tname).second) return;
            if (const auto* t = find_target(config, tname)) {
                for (const auto& link : t->at("links")) {
                    if (find_target(config, link.get<std::string>()) != nullptr)
                        dfs(link.get<std::string>());
                }
            }
        };
        dfs(start_target);
    };

    auto collect_kit_closure = [&](const std::string& start_kit) {
        std::function<void(const std::string&)> dfs = [&](const std::string& kname) {
            if (!visible_kits.insert(kname).second) return;
            if (const auto* k = find_kit(config, kname)) {
                collect_target_closure(k->at("target").get<std::string>());
                for (const auto& dep_k : k->at("depends"))
                    dfs(dep_k.get<std::string>());
            }
        };
        dfs(start_kit);
    };

    if (!focus_target_q.empty()) {
        std::vector<std::string> names;
        for (const auto& t : config.at("targets")) names.push_back(t.at("name"));
        const auto chosen = resolve_single_match(names, focus_target_q, "target", yes);
        collect_target_closure(chosen);
        focus_label = "target: " + chosen;
        default_dump_name = chosen + "-depmap.txt";
    } else if (!focus_kit_q.empty()) {
        std::vector<std::string> names;
        for (const auto& k : config.at("kits")) names.push_back(k.at("name"));
        const auto chosen = resolve_single_match(names, focus_kit_q, "kit", yes);
        collect_kit_closure(chosen);
        focus_label = "kit: " + chosen;
        default_dump_name = chosen + "-depmap.txt";
    } else if (!focus_file_q.empty()) {
        std::vector<std::string> paths;
        for (const auto& f : config.at("files")) paths.push_back(f.at("path"));
        const auto chosen = resolve_single_match(paths, focus_file_q, "file", yes);
        focused_file_path = chosen;
        const auto it = std::find_if(config.at("files").begin(), config.at("files").end(),
                                     [&](const Json& f) { return f.at("path") == chosen; });
        require(it != config.at("files").end(), "File not found: " + chosen);
        collect_target_closure(it->at("target").get<std::string>());
        const auto fkit = it->at("kit").get<std::string>();
        if (!fkit.empty()) collect_kit_closure(fkit);
        focus_label = "file: " + chosen;
        default_dump_name = fs::path(chosen).stem().string() + "-depmap.txt";
    } else {
        for (const auto& t : config.at("targets")) visible_targets.insert(t.at("name"));
        for (const auto& k : config.at("kits")) visible_kits.insert(k.at("name"));
    }

    if (tree_json) {
        Json out_targets = Json::array(), out_kits = Json::array(), out_classes = Json::array(),
             out_files = Json::array(), out_tests = Json::array();
        const auto ns = config.at("namespace").get<std::string>();
        for (const auto& t : config.at("targets")) {
            if (!visible_targets.contains(t.at("name"))) continue;
            auto copy = t;
            copy["cmakeTarget"] = detail::cmake_target_name(config, t);
            if (t.at("kind") != "EXECUTABLE") {
                copy["alias"] = ns + "::" + t.at("name").get<std::string>();
            }
            out_targets.push_back(std::move(copy));
        }
        for (const auto& k : config.at("kits"))
            if (visible_kits.empty() ? visible_targets.contains(k.at("target")) : visible_kits.contains(k.at("name")))
                out_kits.push_back(k);
        for (const auto& cls : config.at("classes")) {
            const bool match_cls = !focus_kit_q.empty()
                ? visible_kits.contains(cls.at("kit").get<std::string>())
                : visible_targets.contains(cls.at("target"));
            if (match_cls) out_classes.push_back(cls);
        }
        for (const auto& f : config.at("files")) {
            const bool match_file = focused_file_path
                ? f.at("path") == *focused_file_path
                : (!focus_kit_q.empty()
                    ? visible_kits.contains(f.at("kit").get<std::string>())
                    : visible_targets.contains(f.at("target")));
            if (match_file) out_files.push_back(f);
        }
        for (const auto& tc : config.value("testCases", Json::array()))
            if (visible_targets.contains(tc.at("target"))) out_tests.push_back(tc);
        std::cout << json_text(Json{
            {"focus", focus_label}, {"targets", out_targets}, {"kits", out_kits},
            {"classes", out_classes}, {"files", out_files},
            {"dependencies", config.at("dependencies")},
            {"vendors", config.value("vendors", Json::array())},
            {"testCases", out_tests}
        });
        return;
    }

    std::ostringstream diagram;
    const auto& targets = config.at("targets");
    std::map<std::string, std::string> target_kinds;
    for (const auto& t : targets) target_kinds[t.at("name")] = t.at("kind");

    diagram << "================================================================\n"
            << "  UML Architecture: " << config.at("name").get<std::string>()
            << "  (C++" << config.at("standard").get<int>() << ")";
    if (!focus_label.empty()) diagram << "  [Focus: " << focus_label << "]";
    diagram << "\n  Auto-generated by cmint (cmint tree)\n"
            << "================================================================\n";

    if (focused_file_path) {
        const auto it = std::find_if(config.at("files").begin(), config.at("files").end(),
                                     [&](const Json& f) { return f.at("path") == *focused_file_path; });
        const auto& f = *it;
        const auto includes = direct_registered_includes(root, config, f);
        std::vector<std::string> flines{
            "<<FILE>> " + f.at("path").get<std::string>(),
            "target: " + f.at("target").get<std::string>() +
                "   visibility: " + f.at("visibility").get<std::string>() +
                (f.at("kit").get<std::string>().empty() ? "" : "   kit: " + f.at("kit").get<std::string>())
        };
        diagram << '\n';
        for (const auto& line : build_uml_box(flines, 56)) diagram << "  " << line << '\n';
        if (!includes.empty()) {
            diagram << "     |\n";
            for (std::size_t idx = 0; idx < includes.size(); ++idx)
                diagram << "     " << (idx + 1 == includes.size() ? "`-- " : "+-- ")
                        << "<<includes>> ---> " << includes[idx] << '\n';
        }
    }

    for (const auto& t : targets) {
        const auto tname = t.at("name").get<std::string>();
        if (!visible_targets.contains(tname)) continue;
        const auto kind = t.at("kind").get<std::string>();
        const auto path_info = target_paths_summary(t);

        const auto cm_name = detail::cmake_target_name(config, t);
        const auto ns = config.at("namespace").get<std::string>();
        const auto cmake_meta = kind != "EXECUTABLE"
            ? "   cmake: " + cm_name + " (" + ns + "::" + tname + ")"
            : "";
        std::vector<std::string> box_lines{
            "<<" + kind + (t.value("test", false) ? ":TEST" : "") + ">> " + tname + " [" + kind + "]",
            "ns: " + t.at("namespace").get<std::string>() + "   path: " + path_info + cmake_meta
        };

        std::vector<std::string> opts_section;
        const auto def_scopes = t.value("defineScopes", Json::object());
        for (const auto& def : t.value("defines", Json::array())) {
            const auto val = def.get<std::string>();
            const auto scope = kind == "INTERFACE" ? std::string("INTERFACE") : def_scopes.value(val, "PRIVATE");
            opts_section.push_back("  define (" + scope + ") " + val);
        }
        if (t.value("warningsAsErrors", false))
            opts_section.push_back("  options: warnings-as-errors");
        if (t.value("unityBuild", false))
            opts_section.push_back("  options: unity-build");
        if (t.value("gui", false))
            opts_section.push_back("  options: win32-gui");
        if (t.contains("exceptions") && !t.at("exceptions").get<bool>())
            opts_section.push_back("  options: no-exceptions");
        if (t.contains("rtti") && !t.at("rtti").get<bool>())
            opts_section.push_back("  options: no-rtti");
        if (!t.value("pch", Json::array()).empty())
            opts_section.push_back("  pch: " + join_json_csv(t.at("pch")));
        if (!t.value("compileOptions", Json::array()).empty())
            opts_section.push_back("  compile: " + join_json_csv(t.at("compileOptions")));
        if (!t.value("linkOptions", Json::array()).empty())
            opts_section.push_back("  link: " + join_json_csv(t.at("linkOptions")));
        if (!t.value("assets", Json::array()).empty())
            opts_section.push_back("  assets: " + join_json_csv(t.at("assets")));
        if (!opts_section.empty()) {
            box_lines.push_back("---");
            box_lines.push_back("Build Options:");
            box_lines.insert(box_lines.end(), opts_section.begin(), opts_section.end());
        }

        std::vector<std::string> kit_section;
        for (const auto& kit : config.at("kits")) {
            if (kit.at("target") != tname) continue;
            const auto kname = kit.at("name").get<std::string>();
            if (!focus_kit_q.empty() && !visible_kits.contains(kname)) continue;
            const auto vis = kit.at("visibility").get<std::string>();
            const auto tmpl_tag = kit.value("template", false) ? ", template" : "";
            kit_section.push_back("  <<" + vis + ">> kit " + kname + " [" + vis + tmpl_tag + "] (" + kit_path_summary(t, kit) + ")");
            for (const auto& dep_kit : kit.at("depends"))
                kit_section.push_back("      --- <<uses>> ---> kit " + dep_kit.get<std::string>());
            for (const auto& pkg : kit.value("packages", Json::array()))
                kit_section.push_back("      --- <<vcpkg>> --> pkg " + pkg.get<std::string>());
            for (const auto& vname : kit.value("vendors", Json::array()))
                kit_section.push_back("      --- <<vendor>> -> vendor " + vname.get<std::string>());
        }
        if (!kit_section.empty()) {
            box_lines.push_back("---");
            box_lines.push_back("Kits:");
            box_lines.insert(box_lines.end(), kit_section.begin(), kit_section.end());
        }

        std::vector<std::string> class_section;
        for (const auto& cls : config.at("classes")) {
            if (cls.at("target") != tname) continue;
            if (!focus_kit_q.empty() && !visible_kits.contains(cls.at("kit").get<std::string>())) continue;
            std::string tmpl_suffix;
            if (cls.at("template") == true) {
                tmpl_suffix = "<" + cls.value("templateParams", std::string("typename T")) + ">";
                if (!cls.value("source", std::string()).empty()) tmpl_suffix += " [split]";
            }
            class_section.push_back("  class " + cls.at("name").get<std::string>() +
                tmpl_suffix + " [kit=" + cls.at("kit").get<std::string>() + "]");
        }
        if (!class_section.empty()) {
            box_lines.push_back("---");
            box_lines.push_back("Classes:");
            box_lines.insert(box_lines.end(), class_section.begin(), class_section.end());
        }

        std::vector<std::string> test_section;
        for (const auto& test : config.value("testCases", Json::array()))
            if (test.at("target") == tname)
                test_section.push_back("  test " + test.at("name").get<std::string>() + " [" +
                    test.at("type").get<std::string>() +
                    (test.at("enabled") == true ? ", enabled]" : ", disabled]") +
                    (test.at("runner") == "" ? "" : " -> " + test.at("runner").get<std::string>()));
        if (!test_section.empty()) {
            box_lines.push_back("---");
            box_lines.push_back("Tests:");
            box_lines.insert(box_lines.end(), test_section.begin(), test_section.end());
        }

        if (tree_files) {
            std::vector<std::string> file_section;
            for (const auto& f : config.at("files")) {
                if (f.at("target") != tname) continue;
                if (!focus_kit_q.empty() && !visible_kits.contains(f.at("kit").get<std::string>())) continue;
                file_section.push_back("  " + f.at("path").get<std::string>() + " [" +
                    f.at("visibility").get<std::string>() +
                    (f.at("kit").get<std::string>().empty() ? "" : ", kit=" + f.at("kit").get<std::string>()) + "]");
            }
            if (!file_section.empty()) {
                box_lines.push_back("---");
                box_lines.push_back("Files:");
                box_lines.insert(box_lines.end(), file_section.begin(), file_section.end());
            }
        }

        diagram << '\n';
        for (const auto& line : build_uml_box(box_lines, 56)) diagram << "  " << line << '\n';

        std::set<std::string> vendor_ctargets;
        for (const auto& v : config.value("vendors", Json::array()))
            vendor_ctargets.insert(v.at("cmakeTarget").get<std::string>());
        std::vector<std::string> edges;
        for (const auto& link : t.at("links")) {
            const auto lname = link.get<std::string>();
            const auto scope = kind == "INTERFACE" ? std::string("INTERFACE") :
                t.at("linkScopes").value(lname, kind == "EXECUTABLE" ? "PRIVATE" : "PUBLIC");
            const auto target_tag = target_kinds.contains(lname)
                ? "[" + target_kinds.at(lname) + "]"
                : (vendor_ctargets.contains(lname) ? "<<vendor>>" : "<<vcpkg>>");
            edges.push_back("<<" + scope + ">> ---> " + lname + " " + target_tag);
        }
        for (const auto& slib : t.value("systemLibs", Json::array()))
            edges.push_back("<<syslib>> ---> " + slib.get<std::string>());
        if (!edges.empty()) {
            diagram << "     |\n";
            for (std::size_t e = 0; e < edges.size(); ++e)
                diagram << "     " << (e + 1 == edges.size() ? "`-- " : "+-- ") << edges[e] << '\n';
        }
    }

    const auto content = diagram.str();
    const auto line_count = static_cast<int>(std::count(content.begin(), content.end(), '\n'));

    if (!explicit_output.empty()) {
        write_diagram_file(explicit_output, content);
        std::cout << terminal::color(terminal::success) << terminal::icon_ok() << ' '
                  << terminal::color(terminal::reset)
                  << "Saved dependency map (" << line_count << " lines) to: "
                  << fs::absolute(explicit_output).lexically_normal().string() << '\n';
        return;
    }

    if (terminal::use_tui() && !yes && !has_explicit_limit && focus_file_q.empty()) {
        std::string init_focus_target;
        std::string init_focus_kit;
        if (!focus_kit_q.empty() && !visible_kits.empty()) {
            init_focus_kit = focus_label.starts_with("kit: ") ? focus_label.substr(5) : "";
        } else if (!focus_target_q.empty() && !visible_targets.empty()) {
            init_focus_target = focus_label.starts_with("target: ") ? focus_label.substr(8) : "";
        }
        tui::run_interactive_tree(root, config, tree_files, init_focus_target, init_focus_kit,
                                  default_dump_name, [&] { return content; });
        return;
    }

    const bool should_prompt = !yes && line_count > max_lines &&
                               (has_explicit_limit || terminal::is_tty());
    if (should_prompt) {
        std::cout << terminal::color(terminal::warning) << "Notice:" << terminal::color(terminal::reset)
                  << " Diagram has " << line_count << " lines (exceeds " << max_lines
                  << "-line display limit; tip: narrow with --target, --kit, or --file).\n";
        const auto choice = input_value(
            "Choose output mode", "dump", {"terminal", "dump"}, {}, false, std::nullopt, false,
            {{"terminal", "Display full diagram in terminal"},
             {"dump", "Dump diagram to file [" + default_dump_name + "]"}});
        if (choice == "dump") {
            const auto chosen_file = prompt("Output file path (Enter for default; q cancels)", default_dump_name);
            write_diagram_file(chosen_file, content);
            std::cout << "Saved dependency map (" << line_count << " lines) to: "
                      << fs::absolute(chosen_file).lexically_normal().string() << '\n';
            return;
        }
    }
    std::cout << content;
}
} // namespace cmint
