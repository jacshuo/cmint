#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cmint {
namespace {
using detail::require;
using detail::join_csv;
using detail::join_json_csv;
using detail::find_target;
using detail::find_target_mut;
using detail::find_kit;
using detail::find_kit_mut;

std::pair<std::string, std::vector<std::string>> parse_port_spec(const std::string& spec) {
    std::string name = trim(spec);
    require(!name.empty(), "Port name cannot be empty");
    std::vector<std::string> features;
    const auto open = name.find('[');
    if (open != std::string::npos) {
        require(name.back() == ']', "Expected port[feature1,feature2]");
        features = split(name.substr(open + 1, name.size() - open - 2), ',');
        name.resize(open);
    }
    return {name, features};
}

const Json* find_dep(const Json& config, const std::string& port) {
    for (const auto& dep : config.at("dependencies"))
        if (dep.at("port") == port) return &dep;
    return nullptr;
}

int find_dep_index(const Json& config, const std::string& port) {
    const auto& deps = config.at("dependencies");
    for (std::size_t i = 0; i < deps.size(); ++i)
        if (deps.at(i).at("port") == port) return static_cast<int>(i);
    return -1;
}

bool kit_has_package(const Json& kit, const std::string& port) {
    if (!kit.contains("packages") || !kit.at("packages").is_array()) return false;
    for (const auto& p : kit.at("packages"))
        if (p == port) return true;
    return false;
}

bool target_links_dep(const Json& t, const Json& dep) {
    if (dep.at("targets").empty()) return false;
    for (const auto& imported : dep.at("targets"))
        if (std::find(t.at("links").begin(), t.at("links").end(), imported) != t.at("links").end())
            return true;
    return false;
}

std::string target_dep_scope(const Json& t, const Json& dep) {
    if (t.at("kind") == "INTERFACE") return "INTERFACE";
    const std::string fallback = t.at("kind") == "EXECUTABLE" ? "PRIVATE" : "PUBLIC";
    for (const auto& imported : dep.at("targets")) {
        const auto key = imported.get<std::string>();
        if (t.contains("linkScopes") && t.at("linkScopes").contains(key))
            return t.at("linkScopes").at(key).get<std::string>();
    }
    return fallback;
}

std::vector<std::string> linked_targets_for_dep(const Json& config, const Json& dep) {
    std::vector<std::string> result;
    const auto port = dep.at("port").get<std::string>();
    for (const auto& t : config.at("targets")) {
        bool linked = target_links_dep(t, dep);
        if (!linked) {
            for (const auto& k : config.at("kits")) {
                if (k.at("target") == t.at("name") && kit_has_package(k, port)) {
                    linked = true;
                    break;
                }
            }
        }
        if (linked) result.push_back(t.at("name").get<std::string>());
    }
    return result;
}

std::vector<std::string> linked_kits_for_dep(const Json& config, const std::string& port,
                                             const std::string& owner_target = "") {
    std::vector<std::string> result;
    for (const auto& k : config.at("kits")) {
        if (!owner_target.empty() && k.at("target") != owner_target) continue;
        if (kit_has_package(k, port)) result.push_back(k.at("name").get<std::string>());
    }
    return result;
}

std::string target_paths_summary(const Json& t) {
    const auto root = t.at("root").get<std::string>();
    const auto base = root.empty() ? std::string("") : root + "/";
    const auto kind = t.at("kind").get<std::string>();
    if (kind == "EXECUTABLE") return base + "src/";
    const auto inc_prefix = t.contains("includePrefix")
        ? t.at("includePrefix").get<std::string>()
        : t.at("namespace").get<std::string>();
    if (kind == "INTERFACE") return base + "include/" + inc_prefix + "/";
    return base + "include/" + inc_prefix + "/ | " + base + "src/";
}

std::string kit_path_summary(const Json& t, const Json& k) {
    const auto root = t.at("root").get<std::string>();
    const auto base = root.empty() ? std::string("") : root + "/";
    const auto kind = t.at("kind").get<std::string>();
    const auto vis = k.at("visibility").get<std::string>();
    const auto kname = k.at("name").get<std::string>();
    if (vis == "public") {
        const auto inc_prefix = t.contains("includePrefix")
            ? t.at("includePrefix").get<std::string>()
            : t.at("namespace").get<std::string>();
        return base + "include/" + inc_prefix + "/" + kname + "/";
    }
    return base + (kind == "EXECUTABLE" ? "src/" : "src/internal/") + kname + "/";
}

std::vector<std::string> build_uml_box(const std::vector<std::string>& lines, std::size_t min_width = 48) {
    std::size_t width = min_width;
    for (const auto& line : lines)
        if (line != "---") width = std::max(width, line.size());
    std::vector<std::string> box;
    const std::string border = "+" + std::string(width + 2, '-') + "+";
    box.push_back(border);
    for (const auto& line : lines) {
        if (line == "---") {
            box.push_back(border);
        } else {
            box.push_back("| " + line + std::string(width - line.size(), ' ') + " |");
        }
    }
    box.push_back(border);
    return box;
}

bool dep_is_exported(const Json& config, const Json& dep) {
    if (dep.at("targets").empty()) return false;
    for (const auto& t : config.at("targets")) {
        if (t.at("kind") == "EXECUTABLE") continue;
        for (const auto& imported : dep.at("targets")) {
            if (std::find(t.at("links").begin(), t.at("links").end(), imported) == t.at("links").end()) continue;
            if (t.at("kind") == "STATIC" || t.at("kind") == "INTERFACE" ||
                t.at("linkScopes").value(imported.get<std::string>(), "PUBLIC") == "PUBLIC")
                return true;
        }
    }
    return false;
}

std::string render_single_dep_tree(const Json& config, const Json& dep, const std::string& prefix = "") {
    std::ostringstream out;
    const auto port = dep.at("port").get<std::string>();
    std::string port_title = "<<vcpkg>> " + port;
    if (!dep.at("features").empty()) port_title += "[" + join_json_csv(dep.at("features")) + "]";
    if (!dep.at("defaultFeatures").get<bool>()) port_title += " (no-default-features)";
    const auto pkg = dep.at("package").get<std::string>();
    std::string mapping_line = pkg.empty()
        ? "manifest-only (no CMake target mapping)"
        : "package=" + pkg + ", mode=" + dep.value("mode", "CONFIG") +
          ", targets=" + join_json_csv(dep.at("targets"));
    std::vector<std::string> pkg_lines{port_title, mapping_line};
    if (dep_is_exported(config, dep))
        pkg_lines.push_back("export: propagated in PackageConfig.cmake");
    for (const auto& line : build_uml_box(pkg_lines, 54))
        out << prefix << line << '\n';

    const auto targets = linked_targets_for_dep(config, dep);
    if (targets.empty()) {
        out << prefix << "   |\n";
        out << prefix << "   `-- (unlinked: no target or kit depends on this package)\n";
        return out.str();
    }
    out << prefix << "   ^\n";
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const bool last_t = i + 1 == targets.size();
        const auto* t = find_target(config, targets[i]);
        const auto kind = t ? t->at("kind").get<std::string>() : "UNKNOWN";
        const auto scope = t && target_links_dep(*t, dep)
            ? (kind == "INTERFACE" ? std::string("INTERFACE") : target_dep_scope(*t, dep))
            : std::string("manifest");
        std::vector<std::string> t_lines{
            "<<" + kind + ">> target: " + targets[i] + " [" + kind + "] (" + scope + ")"
        };
        if (t) t_lines.push_back("path: " + target_paths_summary(*t));
        const auto kits = linked_kits_for_dep(config, port, targets[i]);
        if (!kits.empty()) {
            t_lines.push_back("---");
            for (std::size_t j = 0; j < kits.size(); ++j) {
                const bool last_k = j + 1 == kits.size();
                const auto* k = find_kit(config, kits[j]);
                const auto vis = k ? k->at("visibility").get<std::string>() : "";
                std::string kline = std::string(last_k ? "`-- " : "+-- ") + "<<" + vis + ">> kit: " + kits[j] +
                                    " [" + vis + "]";
                if (t && k) kline += "  (" + kit_path_summary(*t, *k) + ")";
                t_lines.push_back(kline);
            }
        }
        const auto t_box = build_uml_box(t_lines, 46);
        const std::string edge_label = "<<" + scope + ">>";
        const std::string connector = std::string(last_t ? "`--" : "+--") + " " + edge_label + " ---";
        const std::string top_pad = "|" + std::string(connector.size() - 1, ' ');
        const std::string cont_pad = std::string(last_t ? " " : "|") + std::string(connector.size() - 1, ' ');
        out << prefix << "   |\n";
        for (std::size_t row = 0; row < t_box.size(); ++row) {
            if (row == 0) out << prefix << "   " << top_pad << t_box[row] << '\n';
            else if (row == 1) out << prefix << "   " << connector << t_box[row] << '\n';
            else out << prefix << "   " << cont_pad << t_box[row] << '\n';
        }
    }
    return out.str();
}

void link_dep_to_target(Json& config, const Json& dep, const std::string& target_name,
                        const std::string& scope) {
    require(!dep.at("targets").empty(), "Manifest-only dependency cannot be linked to targets");
    auto* t = find_target_mut(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    const bool is_iface = t->at("kind") == "INTERFACE";
    require(is_iface || scope == "PRIVATE" || scope == "PUBLIC", "Visibility must be PRIVATE or PUBLIC");
    for (const auto& imported : dep.at("targets")) {
        if (std::find((*t)["links"].begin(), (*t)["links"].end(), imported) == (*t)["links"].end())
            (*t)["links"].push_back(imported);
        if (!is_iface) (*t)["linkScopes"][imported.get<std::string>()] = scope;
    }
}

void link_dep_to_kit(Json& config, const Json& dep, const std::string& kit_name,
                     const std::string& scope, bool update_existing_scope) {
    auto* k = find_kit_mut(config, kit_name);
    require(k != nullptr, "Unknown kit: " + kit_name);
    const auto owner_name = k->at("target").get<std::string>();
    const auto* owner = find_target(config, owner_name);
    require(owner != nullptr, "Unknown target: " + owner_name);
    if (!dep.at("targets").empty()) {
        if (!target_links_dep(*owner, dep) || update_existing_scope) {
            link_dep_to_target(config, dep, owner_name, scope);
        }
    }
    if (!k->contains("packages")) (*k)["packages"] = Json::array();
    const auto port = dep.at("port").get<std::string>();
    if (!kit_has_package(*k, port)) (*k)["packages"].push_back(port);
}

void unlink_dep_from_kit(Json& config, const std::string& port, const std::string& kit_name) {
    auto* k = find_kit_mut(config, kit_name);
    require(k != nullptr, "Unknown kit: " + kit_name);
    if (!k->contains("packages")) return;
    auto& pkgs = (*k)["packages"];
    pkgs.erase(std::remove(pkgs.begin(), pkgs.end(), port), pkgs.end());
    if (pkgs.empty()) k->erase("packages");
}

bool other_dep_provides_target(const Json& config, const std::string& exclude_port,
                               const std::string& imported) {
    for (const auto& dep : config.at("dependencies")) {
        if (dep.at("port") == exclude_port) continue;
        if (std::find(dep.at("targets").begin(), dep.at("targets").end(), imported) != dep.at("targets").end())
            return true;
    }
    return false;
}

void unlink_dep_from_target(Json& config, const Json& dep, const std::string& target_name) {
    auto* t = find_target_mut(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name);
    const auto port = dep.at("port").get<std::string>();
    for (const auto& imported : dep.at("targets")) {
        const auto key = imported.get<std::string>();
        if (other_dep_provides_target(config, port, key)) continue;
        auto& links = (*t)["links"];
        links.erase(std::remove(links.begin(), links.end(), imported), links.end());
        (*t)["linkScopes"].erase(key);
    }
    for (auto& k : config["kits"]) {
        if (k.at("target") != target_name || !k.contains("packages")) continue;
        auto& pkgs = k["packages"];
        pkgs.erase(std::remove(pkgs.begin(), pkgs.end(), port), pkgs.end());
        if (pkgs.empty()) k.erase("packages");
    }
}

void remove_dep_completely(Json& config, const std::string& port) {
    auto& deps = config["dependencies"];
    const auto idx = find_dep_index(config, port);
    require(idx >= 0, "Dependency not found: " + port);
    const auto removed = deps.at(idx);
    deps.erase(deps.begin() + idx);
    for (auto& t : config["targets"]) {
        for (const auto& imported : removed.at("targets")) {
            const auto key = imported.get<std::string>();
            if (other_dep_provides_target(config, port, key)) continue;
            auto& links = t["links"];
            links.erase(std::remove(links.begin(), links.end(), imported), links.end());
            t["linkScopes"].erase(key);
        }
    }
    for (auto& k : config["kits"]) {
        if (!k.contains("packages")) continue;
        auto& pkgs = k["packages"];
        pkgs.erase(std::remove(pkgs.begin(), pkgs.end(), port), pkgs.end());
        if (pkgs.empty()) k.erase("packages");
    }
}

void update_dep_mapping(Json& config, int dep_index, const std::string& new_package,
                        const std::vector<std::string>& new_targets, const std::string& new_mode,
                        const std::vector<std::string>& new_features, bool new_default_features) {
    auto& dep = config["dependencies"].at(dep_index);
    const auto port = dep.at("port").get<std::string>();
    const auto old_targets = dep.at("targets").get<std::vector<std::string>>();
    // Record which project targets currently link this dependency and with what scope.
    std::vector<std::pair<std::string, std::string>> previous_links;
    for (const auto& t : config.at("targets")) {
        if (target_links_dep(t, dep))
            previous_links.emplace_back(t.at("name").get<std::string>(), target_dep_scope(t, dep));
    }
    for (auto& t : config["targets"]) {
        for (const auto& old_imported : old_targets) {
            if (other_dep_provides_target(config, port, old_imported)) continue;
            auto& links = t["links"];
            links.erase(std::remove(links.begin(), links.end(), old_imported), links.end());
            t["linkScopes"].erase(old_imported);
        }
    }
    dep["package"] = new_package;
    dep["targets"] = new_targets;
    dep["mode"] = new_mode;
    dep["features"] = new_features;
    dep["defaultFeatures"] = new_default_features;
    if (!new_targets.empty()) {
        for (const auto& [target_name, scope] : previous_links)
            link_dep_to_target(config, dep, target_name, scope);
    } else {
        for (auto& k : config["kits"]) {
            if (!k.contains("packages")) continue;
            auto& pkgs = k["packages"];
            pkgs.erase(std::remove(pkgs.begin(), pkgs.end(), port), pkgs.end());
            if (pkgs.empty()) k.erase("packages");
        }
    }
}

struct UsageHint {
    std::string package;
    std::string targets;
    std::string mode{"CONFIG"};
};

std::optional<UsageHint> probe_vcpkg_usage(const fs::path& root, const std::string& port_name) {
    const auto local = local_config(root);
    auto vcpkg = local.value("vcpkgRoot", "");
    if (vcpkg.empty()) vcpkg = environment("VCPKG_ROOT");
    if (vcpkg.empty()) return std::nullopt;
    const auto usage_path = fs::path(vcpkg) / "ports" / port_name / "usage";
    if (!fs::is_regular_file(usage_path)) return std::nullopt;
    try {
        const auto text = read_text(usage_path);
        UsageHint hint;
        static const std::regex find_pkg_re(
            R"(find_package\s*\(\s*([A-Za-z][A-Za-z0-9_.+-]*)(?:\s+(CONFIG|MODULE))?)");
        static const std::regex link_re(
            R"(target_link_libraries\s*\([^)]*?\b(?:PRIVATE|PUBLIC|INTERFACE)\s+([^)]+)\))");
        static const std::regex tok_re(
            R"([A-Za-z_][A-Za-z0-9_.+-]*(?:::[A-Za-z0-9_.+-]+)+)");
        std::smatch match;
        if (std::regex_search(text, match, find_pkg_re)) {
            hint.package = match[1].str();
            if (match[2].matched) hint.mode = match[2].str();
        }
        std::vector<std::string> found_targets;
        for (std::sregex_iterator it(text.begin(), text.end(), link_re), end; it != end; ++it) {
            const auto body = (*it)[1].str();
            for (std::sregex_iterator tit(body.begin(), body.end(), tok_re), tend; tit != tend; ++tit) {
                const auto tok = tit->str();
                if (std::find(found_targets.begin(), found_targets.end(), tok) == found_targets.end())
                    found_targets.push_back(tok);
            }
        }
        hint.targets = join_csv(found_targets);
        if (!hint.package.empty()) return hint;
    } catch (...) {
    }
    return std::nullopt;
}

bool can_auto_configure(const fs::path& root, const Json& config) {
    const auto local = local_config(root);
    if (local.empty()) return false;
    if (local.value("host", "") != host_os()) return false;
    if (config.at("vcpkg").get<bool>()) {
        auto vcpkg = local.value("vcpkgRoot", "");
        if (vcpkg.empty()) vcpkg = environment("VCPKG_ROOT");
        if (vcpkg.empty() || !fs::exists(fs::path(vcpkg) / "scripts/buildsystems/vcpkg.cmake"))
            return false;
    }
    return true;
}

void maybe_auto_install(const fs::path& root, const Json& config, bool build, bool dry_run, bool no_install) {
    if (dry_run || no_install) return;
    if (!can_auto_configure(root, config)) {
        std::cout << terminal::color(terminal::warning) << "Note:" << terminal::color(terminal::reset)
                  << " Configuration saved, but local toolchain/vcpkg is not ready for automatic install.\n"
                  << "Run 'cmint local' (with --vcpkg-root) and 'cmint build' to install and compile.\n";
        return;
    }
    std::cout << '\n' << terminal::color(terminal::heading)
              << (build ? "Installing dependencies and building project"
                        : "Syncing CMake configuration")
              << terminal::color(terminal::reset) << '\n';
    configure_project(root, build, false);
}

std::string pick_scope_for_target(const Json& config, const std::string& target_name,
                                  const std::optional<std::string>& explicit_scope,
                                  bool yes, const std::string& fallback = "PRIVATE") {
    const auto* t = find_target(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    if (t->at("kind") == "INTERFACE") return "PUBLIC";
    const bool is_exe = t->at("kind") == "EXECUTABLE";
    if (explicit_scope) {
        require(*explicit_scope == "PRIVATE" || *explicit_scope == "PUBLIC",
                "Scope must be PRIVATE or PUBLIC");
        return *explicit_scope;
    }
    const std::string eff_fallback = (fallback == "INTERFACE") ? "PUBLIC" : fallback;
    if (is_exe || yes) return is_exe ? "PRIVATE" : eff_fallback;
    return input_value("Link visibility for target " + target_name + " [" + t->at("kind").get<std::string>() + "]",
                       eff_fallback, {"PRIVATE", "PUBLIC"});
}

std::string resolve_existing_port(const Json& config, const std::string& query, bool yes,
                                  const std::string& title) {
    std::vector<std::string> ports;
    std::map<std::string, std::string> details;
    for (const auto& dep : config.at("dependencies")) {
        const auto port = dep.at("port").get<std::string>();
        ports.push_back(port);
        const auto linked = linked_targets_for_dep(config, dep);
        const auto pkg = dep.at("package").get<std::string>();
        std::string info = pkg.empty() ? "[manifest-only]" : "[" + join_json_csv(dep.at("targets")) + "]";
        if (!linked.empty()) info += " -> " + join_csv(linked);
        details[port] = info;
    }
    if (ports.empty()) {
        if (!query.empty())
            throw std::runtime_error("Dependency not found: " + query + " (no dependencies installed in this project).");
        throw std::runtime_error("No dependencies installed in this project. Run 'cmint deps add <port>' first.");
    }
    if (!query.empty()) {
        const auto exact = std::find(ports.begin(), ports.end(), query);
        if (exact != ports.end()) return *exact;
        const auto matches = matching(ports, query, true);
        if (matches.size() == 1) return matches.front();
        if (yes) {
            require(!matches.empty(), "Dependency not found: " + query);
            throw std::runtime_error("Ambiguous dependency name: " + query +
                                     ". Omit --yes to select interactively.");
        }
    } else {
        require(!yes, "Supply a dependency port name with --yes, or omit --yes to select interactively.");
    }
    return pick(ports, title, query, "", false, {}, details);
}

void interactive_add_links(Json& config, const Json& dep, const std::optional<std::string>& explicit_scope,
                           bool allow_none) {
    require(!dep.at("targets").empty(), "Manifest-only dependency has no CMake targets to link");
    std::vector<std::string> choices;
    std::map<std::string, std::string> details;
    if (allow_none) {
        choices.push_back("-");
        details["-"] = "Manifest only (link later with 'cmint deps edit')";
    }
    std::string default_choice;
    for (const auto& t : config.at("targets")) {
        const auto name = t.at("name").get<std::string>();
        const auto item = "target:" + name;
        if (default_choice.empty()) default_choice = item;
        choices.push_back(item);
        std::string info = "[" + t.at("kind").get<std::string>() + "]";
        if (target_links_dep(t, dep)) info += " (linked: " + target_dep_scope(t, dep) + ")";
        details[item] = info;
    }
    for (const auto& k : config.at("kits")) {
        const auto name = k.at("name").get<std::string>();
        const auto item = "kit:" + name;
        choices.push_back(item);
        std::string info = "[target=" + k.at("target").get<std::string>() + ", " +
                           k.at("visibility").get<std::string>() + "]";
        if (kit_has_package(k, dep.at("port").get<std::string>())) info += " (linked)";
        details[item] = info;
    }
    const auto selected = pick(choices,
        "Select target(s) / kit(s) to depend on " + dep.at("port").get<std::string>(),
        "", allow_none ? default_choice : "", true,
        [&](const std::string& text) {
            if (allow_none && text == "-") return;
            const auto tokens = split(text, ',');
            require(!tokens.empty(), "Select at least one target or kit");
            for (const auto& tok : tokens) {
                require(tok != "-", "Cannot combine '-' with targets/kits");
                require(std::find(choices.begin(), choices.end(), tok) != choices.end(),
                        "Unknown target/kit selection: " + tok);
            }
        }, details);
    if (selected == "-") return;
    std::vector<std::string> target_names;
    std::vector<std::string> kit_names;
    for (const auto& tok : split(selected, ',')) {
        if (tok.starts_with("target:")) target_names.push_back(tok.substr(7));
        else if (tok.starts_with("kit:")) kit_names.push_back(tok.substr(4));
    }
    std::map<std::string, std::string> target_scopes;
    for (const auto& tname : target_names) {
        if (!target_scopes.contains(tname))
            target_scopes[tname] = pick_scope_for_target(config, tname, explicit_scope, false);
        link_dep_to_target(config, dep, tname, target_scopes[tname]);
    }
    for (const auto& kname : kit_names) {
        const auto* k = find_kit(config, kname);
        require(k != nullptr, "Unknown kit: " + kname);
        const auto owner = k->at("target").get<std::string>();
        if (!target_scopes.contains(owner)) {
            const auto* t = find_target(config, owner);
            const auto fallback = t && target_links_dep(*t, dep) ? target_dep_scope(*t, dep) : "PRIVATE";
            target_scopes[owner] = pick_scope_for_target(config, owner, explicit_scope, false, fallback);
        }
        link_dep_to_kit(config, dep, kname, target_scopes[owner], true);
    }
}

void list_deps(const Json& config, const Json& opts) {
    const auto filter = search_key(opts.value("filter", ""));
    const auto filter_target = opts.value("target", "");
    const auto filter_kit = opts.value("kit", "");
    auto entries = Json::array();
    for (const auto& dep : config.at("dependencies")) {
        const auto port = dep.at("port").get<std::string>();
        const auto targets = linked_targets_for_dep(config, dep);
        const auto kits = linked_kits_for_dep(config, port);
        if (!filter_target.empty() &&
            std::find(targets.begin(), targets.end(), filter_target) == targets.end())
            continue;
        if (!filter_kit.empty() &&
            std::find(kits.begin(), kits.end(), filter_kit) == kits.end())
            continue;
        if (!filter.empty()) {
            const auto haystack = search_key(port + " " + dep.at("package").get<std::string>() + " " +
                                             join_json_csv(dep.at("targets")) + " " +
                                             join_csv(targets) + " " + join_csv(kits));
            if (haystack.find(filter) == std::string::npos) continue;
        }
        entries.push_back(dep);
    }
    std::sort(entries.begin(), entries.end(), [](const Json& a, const Json& b) {
        return a.at("port").get<std::string>() < b.at("port").get<std::string>();
    });
    if (opts.value("json", false)) {
        std::cout << json_text(entries);
        return;
    }
    const auto size = opts.value("pageSize", 20);
    const auto page = opts.value("page", 1);
    require(size >= 1 && size <= 100 && page >= 1, "Invalid page/page size");
    const auto pages = std::max<std::size_t>(1, (entries.size() + size - 1) / size);
    const bool all = opts.value("all", false);
    require(all || static_cast<std::size_t>(page) <= pages,
            "Page out of range; last page is " + std::to_string(pages));
    const auto start = all ? 0 : (static_cast<std::size_t>(page) - 1) * size;
    const auto end = all ? entries.size() : std::min(entries.size(), start + size);
    std::cout << terminal::color(terminal::heading) << "Dependencies - " << entries.size() << " matches"
              << terminal::color(terminal::reset);
    if (!all) std::cout << "; page " << page << '/' << pages;
    std::cout << '\n';
    if (entries.empty()) {
        std::cout << "  No dependencies installed. Run 'cmint deps add <port>' to add one.\n";
        return;
    }
    for (auto i = start; i < end; ++i) {
        const auto& dep = entries[i];
        std::cout << "\n  [" << i + 1 << "]\n"
                  << render_single_dep_tree(config, dep, "  ");
    }
    if (!all && end < entries.size())
        std::cout << "\n  More: --page " << page + 1
                  << " | narrow with --filter TEXT, --target NAME, --kit NAME | --all | --json\n";
}

void add_dep_command(const fs::path& root, const std::string& port_arg, const Json& opts,
                     bool yes, bool dry_run) {
    auto config = project_config(root);
    std::string spec = port_arg;
    if (spec.empty()) {
        require(!yes, "Supply a vcpkg port name with --yes, or omit --yes to enter interactively.");
        spec = input_value("vcpkg port (e.g. fmt or spdlog[fmt])", "", {}, [&](const std::string& value) {
            const auto [parsed_name, feats] = parse_port_spec(value);
            auto probe = default_config("probe");
            probe["vcpkg"] = true;
            probe["dependencies"].push_back(dependency(value, "-", "", "PRIVATE", "CONFIG"));
            validate_config(probe);
            require(find_dep(config, parsed_name) == nullptr,
                    "Dependency already exists: " + parsed_name + ". Use 'cmint deps edit " + parsed_name + "'.");
            (void)feats;
        });
    }
    const auto [port_name, features] = parse_port_spec(spec);
    if (port_name == "." || port_name == ".." || port_name.find('/') != std::string::npos ||
        port_name.find('\\') != std::string::npos) {
        throw std::runtime_error("Invalid vcpkg port name: '" + port_name +
                                 "'. Use -C/--directory to specify a project directory (e.g. 'cmint deps add fmt -C .').");
    }
    {
        auto probe = default_config("probe");
        probe["vcpkg"] = true;
        probe["dependencies"].push_back(dependency(spec, "-", "", "PRIVATE", "CONFIG"));
        validate_config(probe);
    }
    require(find_dep(config, port_name) == nullptr,
            "Dependency already exists; use 'cmint deps edit " + port_name + "' or remove it first.");

    auto package = opts.value("package", "");
    auto targets_csv = opts.value("targets", "");
    auto mode = opts.value("mode", "CONFIG");
    const auto explicit_scope = opts.contains("scope")
        ? std::optional(opts.at("scope").get<std::string>()) : std::nullopt;
    const auto scope_default = explicit_scope.value_or("PRIVATE");
    const bool no_default_features = opts.value("noDefaultFeatures", false);

    if (package.empty() && !known_dependency_mapping(port_name)) {
        if (yes) {
            // Preserve the standard non-interactive diagnostic.
            (void)dependency(spec, package, targets_csv, scope_default, mode);
        } else {
            const auto hint = probe_vcpkg_usage(root, port_name);
            if (hint) {
                std::cout << "  Detected CMake usage from local vcpkg: package=" << hint->package
                          << ", mode=" << hint->mode;
                if (!hint->targets.empty()) std::cout << ", targets=" << hint->targets;
                std::cout << '\n';
            } else {
                std::cout << "  Port '" << port_name << "' is not in the built-in CMake mapping table.\n"
                          << "  Enter its CMake find_package() info (or '-' for manifest-only).\n";
            }
            package = input_value("CMake package name ('-' for manifest-only)",
                                  hint ? hint->package : "", {}, [&](const std::string& value) {
                                      require(!value.empty(), "Enter a CMake package name or '-'");
                                      if (value != "-") {
                                          auto probe = default_config("probe");
                                          probe["vcpkg"] = true;
                                          probe["dependencies"].push_back(
                                              dependency(port_name, value, "probe::probe", "PRIVATE", "CONFIG"));
                                          validate_config(probe);
                                      }
                                  });
            if (package != "-") {
                targets_csv = input_value("CMake imported targets (comma-separated, e.g. Pkg::lib)",
                                          hint ? hint->targets : "", {}, [&](const std::string& value) {
                                              require(!split(value, ',').empty(), "Supply at least one imported target");
                                              auto probe = default_config("probe");
                                              probe["vcpkg"] = true;
                                              probe["dependencies"].push_back(
                                                  dependency(port_name, package, value, "PRIVATE", mode));
                                              validate_config(probe);
                                          });
                mode = input_value("CMake find_package mode", hint ? hint->mode : mode, {"CONFIG", "MODULE"});
            }
        }
    }

    auto dep = dependency(spec, package, targets_csv, scope_default, mode);
    if (no_default_features) dep["defaultFeatures"] = false;
    config["dependencies"].push_back(dep);
    config["vcpkg"] = true;

    const bool has_target_opt = opts.contains("target");
    const bool has_kit_opt = opts.contains("kit");
    if (dep.at("targets").empty()) {
        require(!has_target_opt && !has_kit_opt, "--target/--kit requires a CMake target mapping");
    } else if (has_target_opt || has_kit_opt) {
        std::map<std::string, std::string> target_scopes;
        if (has_target_opt) {
            for (const auto& tname : split(opts.at("target").get<std::string>(), ',')) {
                if (tname == "-") continue;
                if (!target_scopes.contains(tname))
                    target_scopes[tname] = pick_scope_for_target(config, tname, explicit_scope, yes);
                link_dep_to_target(config, dep, tname, target_scopes[tname]);
            }
        }
        if (has_kit_opt) {
            for (const auto& kname : split(opts.at("kit").get<std::string>(), ',')) {
                if (kname == "-") continue;
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname);
                const auto owner = k->at("target").get<std::string>();
                if (!target_scopes.contains(owner))
                    target_scopes[owner] = pick_scope_for_target(config, owner, explicit_scope, yes);
                link_dep_to_kit(config, dep, kname, target_scopes[owner], true);
            }
        }
    } else if (yes) {
        const auto owner = config.at("targets").at(0).at("name").get<std::string>();
        const auto scope = pick_scope_for_target(config, owner, explicit_scope, true);
        link_dep_to_target(config, dep, owner, scope);
    } else {
        interactive_add_links(config, dep, explicit_scope, true);
    }

    validate_config(config);
    std::cout << '\n' << terminal::color(terminal::heading) << "Dependency plan"
              << terminal::color(terminal::reset) << '\n'
              << render_single_dep_tree(config, dep, "  ");
    save_project(root, config, local_config(root), false, dry_run);
    maybe_auto_install(root, config, true, dry_run, opts.value("noInstall", false));
}

std::vector<std::string> resolve_existing_ports(const Json& config, const std::string& query_csv, bool yes,
                                                const std::string& title) {
    std::vector<std::string> ports;
    std::map<std::string, std::string> details;
    for (const auto& dep : config.at("dependencies")) {
        const auto port = dep.at("port").get<std::string>();
        ports.push_back(port);
        const auto linked = linked_targets_for_dep(config, dep);
        const auto pkg = dep.at("package").get<std::string>();
        std::string info = pkg.empty() ? "[manifest-only]" : "[" + join_json_csv(dep.at("targets")) + "]";
        if (!linked.empty()) info += " -> " + join_csv(linked);
        details[port] = info;
    }
    if (ports.empty()) {
        if (!query_csv.empty())
            throw std::runtime_error("Dependency not found: " + query_csv + " (no dependencies installed in this project).");
        throw std::runtime_error("No dependencies installed in this project. Run 'cmint deps add <port>' first.");
    }
    const auto reject_clear = [](const std::string& v) {
        require(v != "-", "Select at least one dependency, or press q to cancel");
    };
    if (query_csv.empty()) {
        require(!yes, "Supply a port name with --yes, or omit --yes to select interactively.");
        return split(pick(ports, title, "", "", true, reject_clear, details), ',');
    }
    std::vector<std::string> resolved;
    std::set<std::string> seen;
    for (const auto& raw : split(query_csv, ',')) {
        const auto q = trim(raw);
        if (q.empty()) continue;
        const auto exact = std::find(ports.begin(), ports.end(), q);
        std::vector<std::string> picked;
        if (exact != ports.end()) {
            picked.push_back(*exact);
        } else {
            const auto matches = matching(ports, q, true);
            if (matches.size() == 1) picked.push_back(matches.front());
            else if (yes) {
                require(!matches.empty(), "Dependency not found: " + q);
                throw std::runtime_error("Ambiguous dependency: " + q + ". Omit --yes to select interactively.");
            } else {
                picked = split(pick(ports, title, q, "", true, reject_clear, details), ',');
            }
        }
        for (const auto& p : picked)
            if (seen.insert(p).second) resolved.push_back(p);
    }
    return resolved;
}

void remove_dep_command(const fs::path& root, const std::string& port_arg, const Json& opts,
                        bool yes, bool dry_run) {
    auto config = project_config(root);
    if (port_arg.empty() && !yes) {
        std::cout << render_dependency_graph(config);
    }
    const auto ports = resolve_existing_ports(config, port_arg, yes, "Select dependency(s) to remove");
    for (const auto& port : ports) {
        const auto* dep = find_dep(config, port);
        require(dep != nullptr, "Dependency not found: " + port);
    }
    if (!yes) {
        std::cout << '\n' << terminal::color(terminal::heading) << "Will remove dependency"
                  << (ports.size() > 1 ? "s" : "")
                  << terminal::color(terminal::reset) << '\n';
        for (const auto& port : ports)
            std::cout << render_single_dep_tree(config, *find_dep(config, port), "  ");
        const auto label = ports.size() == 1
            ? "Remove '" + ports.front() + "' and unlink it from all targets/kits"
            : "Remove " + std::to_string(ports.size()) + " dependencies (" + join_csv(ports) +
                  ") and unlink them from all targets/kits";
        if (!confirm(label, false))
            throw InputCancelled("Cancelled; project unchanged");
    }
    for (const auto& port : ports) remove_dep_completely(config, port);
    validate_config(config);
    save_project(root, config, local_config(root), false, dry_run);
    maybe_auto_install(root, config, false, dry_run, opts.value("noInstall", false));
}

void edit_dep_command(const fs::path& root, const std::string& port_arg, const Json& opts,
                      bool yes, bool dry_run) {
    auto config = project_config(root);
    const auto original = config;
    const bool has_direct_edits = opts.contains("addTarget") || opts.contains("addKit") ||
                                  opts.contains("removeTarget") || opts.contains("removeKit") ||
                                  opts.contains("target") || opts.contains("scope") ||
                                  opts.contains("package") || opts.contains("targets") ||
                                  opts.contains("mode") || opts.contains("features") ||
                                  opts.contains("defaultFeatures");

    if (port_arg.empty() && !yes) {
        std::cout << render_dependency_graph(config);
    }
    const auto port = resolve_existing_port(config, port_arg, yes, "Select dependency to edit");
    const int dep_index = find_dep_index(config, port);
    require(dep_index >= 0, "Dependency not found: " + port);

    if (has_direct_edits) {
        const auto& dep_ref = config.at("dependencies").at(dep_index);
        if (opts.contains("package") || opts.contains("targets") || opts.contains("mode") ||
            opts.contains("features") || opts.contains("defaultFeatures")) {
            auto pkg = opts.value("package", dep_ref.at("package").get<std::string>());
            if (pkg == "-") pkg.clear();
            auto targets_vec = opts.contains("targets")
                ? (opts.at("targets") == "-" ? std::vector<std::string>{} : split(opts.at("targets").get<std::string>(), ','))
                : dep_ref.at("targets").get<std::vector<std::string>>();
            if (pkg.empty()) targets_vec.clear();
            const auto mode = opts.value("mode", dep_ref.value("mode", "CONFIG"));
            auto features = opts.contains("features")
                ? (opts.at("features") == "-" ? std::vector<std::string>{} : split(opts.at("features").get<std::string>(), ','))
                : dep_ref.at("features").get<std::vector<std::string>>();
            const bool default_features = opts.contains("defaultFeatures")
                ? (opts.at("defaultFeatures") == "true")
                : dep_ref.at("defaultFeatures").get<bool>();
            update_dep_mapping(config, dep_index, pkg, targets_vec, mode, features, default_features);
        }
        const auto explicit_scope = opts.contains("scope")
            ? std::optional(opts.at("scope").get<std::string>()) : std::nullopt;
        if (opts.contains("addTarget")) {
            for (const auto& tname : split(opts.at("addTarget").get<std::string>(), ',')) {
                const auto scope = pick_scope_for_target(config, tname, explicit_scope, yes);
                link_dep_to_target(config, config.at("dependencies").at(dep_index), tname, scope);
            }
        }
        if (opts.contains("addKit")) {
            for (const auto& kname : split(opts.at("addKit").get<std::string>(), ',')) {
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname);
                const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(), explicit_scope, yes);
                link_dep_to_kit(config, config.at("dependencies").at(dep_index), kname, scope, explicit_scope.has_value());
            }
        }
        if (opts.contains("target")) {
            require(opts.contains("scope"),
                    "--target in 'cmint deps edit' requires --scope <PRIVATE|PUBLIC> (use --add-target or --remove-target to change links)");
            const auto tname = opts.at("target").get<std::string>();
            const auto* t = find_target(config, tname);
            require(t != nullptr, "Unknown target: " + tname, ErrorCode::NotFound);
            require(t->at("kind") != "INTERFACE",
                    "INTERFACE target '" + tname + "' always uses INTERFACE linkage");
            require(target_links_dep(*t, config.at("dependencies").at(dep_index)),
                    "Target '" + tname + "' does not link '" + port + "'. Use --add-target first.");
            link_dep_to_target(config, config.at("dependencies").at(dep_index), tname,
                               opts.at("scope").get<std::string>());
        } else if (opts.contains("scope") && !opts.contains("addTarget") && !opts.contains("addKit")) {
            const auto& cur_dep = config.at("dependencies").at(dep_index);
            const auto linked = linked_targets_for_dep(config, cur_dep);
            require(!linked.empty(),
                    "Dependency '" + port + "' is not linked to any target; pass --add-target with --scope.");
            for (const auto& tname : linked) {
                const auto* t = find_target(config, tname);
                if (t && target_links_dep(*t, cur_dep) && t->at("kind") != "INTERFACE")
                    link_dep_to_target(config, cur_dep, tname, opts.at("scope").get<std::string>());
            }
        }
        if (opts.contains("removeKit")) {
            for (const auto& kname : split(opts.at("removeKit").get<std::string>(), ','))
                unlink_dep_from_kit(config, port, kname);
        }
        if (opts.contains("removeTarget")) {
            for (const auto& tname : split(opts.at("removeTarget").get<std::string>(), ','))
                unlink_dep_from_target(config, config.at("dependencies").at(dep_index), tname);
        }
        validate_config(config);
        save_project(root, config, local_config(root), false, dry_run);
        maybe_auto_install(root, config, true, dry_run, opts.value("noInstall", false));
        return;
    }

    require(!yes, "Supply edit flags (e.g. --add-target, --remove-target, --target/--scope) with --yes, "
                  "or omit --yes for interactive editing.");

    bool removed_package = false;
    for (;;) {
        const auto& dep = config.at("dependencies").at(dep_index);
        const bool dirty = config != original;
        std::cout << '\n' << terminal::color(terminal::heading) << "Edit dependency: " << port
                  << (dirty ? " (unsaved changes)" : "") << terminal::color(terminal::reset) << '\n'
                  << render_single_dep_tree(config, dep, "  ");

        std::vector<std::string> actions;
        std::map<std::string, std::string> details;
        if (!dep.at("targets").empty()) {
            actions.push_back("add-link");
            details["add-link"] = "Add target or kit dependency (with visibility)";
            const auto linked = linked_targets_for_dep(config, dep);
            if (!linked.empty()) {
                bool has_configurable_scope = false;
                for (const auto& tname : linked) {
                    const auto* t = find_target(config, tname);
                    if (t && target_links_dep(*t, dep) && t->at("kind") != "INTERFACE") {
                        has_configurable_scope = true;
                        break;
                    }
                }
                if (has_configurable_scope) {
                    actions.push_back("edit-visibility");
                    details["edit-visibility"] = "Change PRIVATE/PUBLIC visibility for a linked target";
                }
                actions.push_back("remove-link");
                details["remove-link"] = "Remove a target or kit dependency link";
            }
        }
        actions.push_back("edit-mapping");
        details["edit-mapping"] = "Edit CMake package, targets, mode, or vcpkg features";
        actions.push_back("remove-package");
        details["remove-package"] = "Remove '" + port + "' completely from the project";
        actions.push_back("save");
        details["save"] = dirty ? "Save changes and apply" : "Finish (no changes)";
        actions.push_back("cancel");
        details["cancel"] = "Discard changes and exit";

        const auto action = pick(actions, "Choose an action for " + port, "", "save", false, {}, details);
        if (action == "cancel") {
            throw InputCancelled("Cancelled; project unchanged");
        }
        if (action == "save") {
            if (!dirty) {
                std::cout << "No changes.\n";
                return;
            }
            break;
        }
        if (action == "add-link") {
            interactive_add_links(config, dep, std::nullopt, false);
        } else if (action == "edit-visibility") {
            std::vector<std::string> editable;
            std::map<std::string, std::string> tdetails;
            for (const auto& tname : linked_targets_for_dep(config, dep)) {
                const auto* t = find_target(config, tname);
                if (!t || !target_links_dep(*t, dep) || t->at("kind") == "INTERFACE") continue;
                editable.push_back(tname);
                tdetails[tname] = "[" + t->at("kind").get<std::string>() + "] current=" + target_dep_scope(*t, dep);
            }
            const auto chosen = pick(editable, "Select target to change visibility", "", "", false, {}, tdetails);
            const auto* t = find_target(config, chosen);
            const auto current = target_dep_scope(*t, dep);
            const auto next_scope = input_value("New visibility for " + chosen, current, {"PRIVATE", "PUBLIC"});
            link_dep_to_target(config, dep, chosen, next_scope);
        } else if (action == "remove-link") {
            std::vector<std::string> removable;
            std::map<std::string, std::string> rdetails;
            for (const auto& tname : linked_targets_for_dep(config, dep)) {
                const auto* t = find_target(config, tname);
                const auto item = "target:" + tname;
                removable.push_back(item);
                rdetails[item] = "[" + t->at("kind").get<std::string>() + "] (" + target_dep_scope(*t, dep) +
                                 ") - also unlinks kits under this target";
            }
            for (const auto& kname : linked_kits_for_dep(config, port)) {
                const auto* k = find_kit(config, kname);
                const auto item = "kit:" + kname;
                removable.push_back(item);
                rdetails[item] = "[target=" + k->at("target").get<std::string>() + "] - unlink kit only";
            }
            const auto chosen = pick(removable, "Select target(s) / kit(s) to unlink from " + port,
                                     "", "", true, {}, rdetails);
            for (const auto& tok : split(chosen, ',')) {
                if (tok.starts_with("target:"))
                    unlink_dep_from_target(config, config.at("dependencies").at(dep_index), tok.substr(7));
                else if (tok.starts_with("kit:"))
                    unlink_dep_from_kit(config, port, tok.substr(4));
            }
        } else if (action == "edit-mapping") {
            const auto current_pkg = dep.at("package").get<std::string>();
            auto next_pkg = input_value("CMake package name ('-' for manifest-only)",
                                        current_pkg.empty() ? "-" : current_pkg);
            if (next_pkg == "-") next_pkg.clear();
            std::vector<std::string> next_targets;
            std::string next_mode = dep.value("mode", "CONFIG");
            if (!next_pkg.empty()) {
                const auto next_targets_str = input_value("CMake imported targets (comma-separated)",
                    join_json_csv(dep.at("targets")), {}, [&](const std::string& val) {
                        require(!split(val, ',').empty(), "Supply at least one imported target");
                    });
                next_targets = split(next_targets_str, ',');
                next_mode = input_value("CMake find_package mode", next_mode, {"CONFIG", "MODULE"});
            }
            const auto current_feats = join_json_csv(dep.at("features"));
            const auto feats_str = input_value("vcpkg features (comma-separated; '-' clears)",
                                               current_feats.empty() ? "-" : current_feats);
            const auto next_feats = feats_str == "-" ? std::vector<std::string>{} : split(feats_str, ',');
            const bool next_default_feats = confirm("Enable port default features", dep.at("defaultFeatures").get<bool>());
            try {
                auto probe = config;
                update_dep_mapping(probe, dep_index, next_pkg, next_targets, next_mode, next_feats, next_default_feats);
                validate_config(probe);
                config = std::move(probe);
            } catch (const std::runtime_error& error) {
                std::cout << "  " << terminal::color(terminal::error) << "Error: " << error.what()
                          << terminal::color(terminal::reset) << "\n  Mapping unchanged.\n";
            }
        } else if (action == "remove-package") {
            if (confirm("Permanently remove '" + port + "' and unlink from all targets/kits", false)) {
                remove_dep_completely(config, port);
                removed_package = true;
                break;
            }
        }
    }

    validate_config(config);
    save_project(root, config, local_config(root), false, dry_run);
    maybe_auto_install(root, config, !removed_package, dry_run, opts.value("noInstall", false));
}
}

std::string render_dependency_graph(const Json& config, const std::string& filter_port) {
    std::ostringstream out;
    const auto& deps = config.at("dependencies");
    if (deps.empty()) {
        out << "Dependencies (0)\n  (none)\n";
        return out.str();
    }
    int shown = 0;
    for (std::size_t i = 0; i < deps.size(); ++i) {
        const auto& dep = deps.at(i);
        if (!filter_port.empty() && dep.at("port") != filter_port) continue;
        ++shown;
        out << "\n  [" << shown << "]\n"
            << render_single_dep_tree(config, dep, "  ");
    }
    std::ostringstream header;
    header << '\n' << terminal::color(terminal::heading) << "Dependencies (" << shown << ")"
           << terminal::color(terminal::reset) << '\n' << out.str();
    return header.str();
}

void deps_command(const fs::path& root, const std::string& action,
                  const std::string& port, const Json& options,
                  bool yes, bool dry_run) {
    const auto abs_root = resolve_project_root(root);
    if (action == "list") {
        list_deps(project_config(abs_root), options);
    } else if (action == "add") {
        add_dep_command(abs_root, port, options, yes, dry_run);
    } else if (action == "edit") {
        edit_dep_command(abs_root, port, options, yes, dry_run);
    } else if (action == "remove") {
        remove_dep_command(abs_root, port, options, yes, dry_run);
    } else {
        throw std::runtime_error("Unknown deps action: " + action);
    }
}

namespace {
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
}

void tree_command(const fs::path& input_root, const Json& options) {
    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    const bool tree_files = options.value("files", false);
    const bool tree_json = options.value("json", false);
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
        for (const auto& t : config.at("targets"))
            if (visible_targets.contains(t.at("name"))) out_targets.push_back(t);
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

        std::vector<std::string> box_lines{
            "<<" + kind + (t.value("test", false) ? ":TEST" : "") + ">> " + tname + " [" + kind + "]",
            "ns: " + t.at("namespace").get<std::string>() + "   path: " + path_info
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
        std::cout << "Saved dependency map (" << line_count << " lines) to: "
                  << fs::absolute(explicit_output).lexically_normal().string() << '\n';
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
}
