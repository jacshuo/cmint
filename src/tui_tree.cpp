#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

namespace cmint::tui {
namespace {

using namespace ftxui;

std::string node_prefix(const Json& t) {
    const auto r = t.value("root", std::string());
    return r.empty() ? std::string() : r + "/";
}

std::string target_include_prefix(const Json& t) {
    if (t.contains("includePrefix")) return t.at("includePrefix").get<std::string>();
    auto ns = t.at("namespace").get<std::string>();
    for (std::size_t pos = 0; (pos = ns.find("::", pos)) != std::string::npos;) {
        ns.replace(pos, 2, "/");
    }
    return ns;
}

std::string kit_dir_summary(const Json& t, const Json& k) {
    const auto base = node_prefix(t);
    const auto vis = k.at("visibility").get<std::string>();
    const auto kname = k.at("name").get<std::string>();
    if (vis == "public") {
        return base + "include/" + target_include_prefix(t) + "/" + kname + "/";
    }
    return base + (t.at("kind") == "EXECUTABLE" ? "src/" : "src/internal/") + kname + "/";
}

std::vector<std::string> scan_direct_includes(const fs::path& root, const Json& config, const Json& file) {
    std::vector<std::string> found;
    if (root.empty()) return found;
    const auto rel = file.at("path").get<std::string>();
    std::error_code ec;
    const auto full = root / rel;
    if (!fs::is_regular_file(full, ec) || ec) return found;
    std::string text;
    try {
        text = read_text(full);
    } catch (...) {
        return found;
    }
    const auto* owner = detail::find_target(config, file.at("target").get<std::string>());
    std::vector<std::string> search_roots;
    if (owner) {
        const auto base = node_prefix(*owner);
        search_roots.push_back(base + "include");
        search_roots.push_back(base + "src");
        search_roots.push_back(base + "src/internal");
        std::set<std::string> seen;
        std::function<void(const Json&)> add_linked = [&](const Json& t) {
            for (const auto& link : t.at("links")) {
                const auto lname = link.get<std::string>();
                if (!seen.insert(lname).second) continue;
                if (const auto* dep_t = detail::find_target(config, lname)) {
                    search_roots.push_back(node_prefix(*dep_t) + "include");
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
        if (match[1] == "\"") {
            candidates.push_back((fs::path(rel).parent_path() / match[2].str()).lexically_normal().generic_string());
        }
        for (const auto& sr : search_roots) {
            candidates.push_back((fs::path(sr) / match[2].str()).lexically_normal().generic_string());
        }
        for (const auto& cand : candidates) {
            for (const auto& f : config.at("files")) {
                const auto fp = f.at("path").get<std::string>();
                if (detail::to_lower_copy(fp) == detail::to_lower_copy(cand)) {
                    if (dedup.insert(fp).second) found.push_back(fp);
                    goto next_line;
                }
            }
        }
    next_line:;
    }
    return found;
}

Color badge_color(const std::string& badge) {
    if (badge == "EXE" || badge == "EXECUTABLE") return Color::MagentaLight;
    if (badge == "STATIC") return Color::Cyan;
    if (badge == "SHARED") return Color::GreenLight;
    if (badge == "INTERFACE") return Color::BlueLight;
    if (badge == "public") return Color::Green;
    if (badge == "internal") return Color::Yellow;
    if (badge == "template") return Color::CyanLight;
    if (badge == "vcpkg") return Color::BlueLight;
    if (badge == "vendor") return Color::Magenta;
    if (badge == "TEST") return Color::YellowLight;
    return Color::GrayLight;
}

Color node_label_color(TreeNodeKind kind) {
    switch (kind) {
        case TreeNodeKind::Group: return Color::CyanLight;
        case TreeNodeKind::Target: return Color::White;
        case TreeNodeKind::Kit: return Color::GreenLight;
        case TreeNodeKind::Class: return Color::YellowLight;
        case TreeNodeKind::File: return Color::GrayLight;
        case TreeNodeKind::Test: return Color::Yellow;
        case TreeNodeKind::Dependency: return Color::BlueLight;
        case TreeNodeKind::Vendor: return Color::MagentaLight;
        case TreeNodeKind::Edge: return Color::GrayDark;
    }
    return Color::White;
}

void write_static_diagram(const fs::path& output_path, const std::string& content) {
    const auto abs_out = fs::absolute(output_path).lexically_normal();
    if (abs_out.has_parent_path()) fs::create_directories(abs_out.parent_path());
    std::ofstream out(abs_out, std::ios::binary | std::ios::trunc);
    if (!out) throw CmintError(ErrorCode::IoError, "Cannot write dependency map: " + abs_out.string());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out) throw CmintError(ErrorCode::IoError, "Failed writing dependency map: " + abs_out.string());
}

std::string join_csv(const Json& arr) {
    std::string out;
    for (const auto& item : arr) {
        if (!out.empty()) out += ", ";
        out += item.is_string() ? item.get<std::string>() : item.dump();
    }
    return out;
}

} // namespace

TreeNode* TreeViewModel::find_mut(const std::string& id) {
    auto it = index_by_id.find(id);
    if (it == index_by_id.end()) return nullptr;
    return &nodes[it->second];
}

const TreeNode* TreeViewModel::find(const std::string& id) const {
    auto it = index_by_id.find(id);
    if (it == index_by_id.end()) return nullptr;
    return &nodes[it->second];
}

void TreeViewModel::toggle_expand(const std::string& id) {
    if (auto* n = find_mut(id)) {
        if (!n->child_ids.empty()) n->expanded = !n->expanded;
    }
}

void TreeViewModel::set_all_expanded(bool expanded) {
    for (auto& n : nodes) {
        if (!n.child_ids.empty()) {
            n.expanded = expanded;
        }
    }
}

std::vector<std::size_t> TreeViewModel::visible_indices(const std::string& filter,
                                                        const std::string& focus_target,
                                                        const std::string& focus_kit) const {
    const auto key = search_key(filter);
    std::set<std::string> allowed_targets;
    std::set<std::string> allowed_kits;

    if (!focus_target.empty()) {
        std::vector<std::string> stack{focus_target};
        while (!stack.empty()) {
            const auto cur = stack.back();
            stack.pop_back();
            if (!allowed_targets.insert(cur).second) continue;
            if (const auto* tn = find("target:" + cur)) {
                for (const auto& u : tn->uses) {
                    if (find("target:" + u)) stack.push_back(u);
                }
            }
        }
    }
    if (!focus_kit.empty()) {
        std::vector<std::string> stack{focus_kit};
        while (!stack.empty()) {
            const auto cur = stack.back();
            stack.pop_back();
            if (!allowed_kits.insert(cur).second) continue;
            if (const auto* kn = find("kit:" + cur)) {
                if (!kn->focus_target.empty()) allowed_targets.insert(kn->focus_target);
                for (const auto& u : kn->uses) {
                    if (u.starts_with("kit ")) {
                        stack.push_back(u.substr(4));
                    }
                }
            }
        }
    }

    auto node_in_focus = [&](const TreeNode& n) {
        if (focus_target.empty() && focus_kit.empty()) return true;
        if (n.kind == TreeNodeKind::Group) return true;
        if (!focus_kit.empty()) {
            if (!n.focus_kit.empty()) return allowed_kits.contains(n.focus_kit);
            if (!n.focus_target.empty()) return allowed_targets.contains(n.focus_target);
            return false;
        }
        if (!n.focus_target.empty()) return allowed_targets.contains(n.focus_target);
        return false;
    };

    std::map<std::string, bool> match_cache;
    std::function<bool(const std::string&)> subtree_matches = [&](const std::string& id) -> bool {
        auto cached = match_cache.find(id);
        if (cached != match_cache.end()) return cached->second;
        const auto* n = find(id);
        if (!n) return false;
        bool in_focus = node_in_focus(*n);
        bool self_match = in_focus && (key.empty() || n->search_text.find(key) != std::string::npos);
        bool child_match = false;
        for (const auto& cid : n->child_ids) {
            if (subtree_matches(cid)) child_match = true;
        }
        const bool ok = (n->kind == TreeNodeKind::Group)
            ? (key.empty() ? (focus_target.empty() && focus_kit.empty() ? true : child_match) : child_match)
            : (self_match || child_match);
        match_cache[id] = ok;
        return ok;
    };

    std::vector<std::size_t> out;
    std::function<void(const std::string&)> walk = [&](const std::string& id) {
        const auto it = index_by_id.find(id);
        if (it == index_by_id.end()) return;
        const auto& n = nodes[it->second];
        if (!subtree_matches(id)) return;
        out.push_back(it->second);
        const bool expand_now = n.expanded || !key.empty() || !focus_target.empty() || !focus_kit.empty();
        if (expand_now) {
            for (const auto& cid : n.child_ids) walk(cid);
        }
    };
    for (const auto& rid : root_ids) walk(rid);
    return out;
}

TreeViewModel build_tree_model(const fs::path& root, const Json& config, bool show_files) {
    TreeViewModel model;
    model.project_name = config.at("name").get<std::string>();
    model.cpp_standard = config.at("standard").get<int>();

    auto add_node = [&](TreeNode node) -> std::string {
        const auto id = node.id;
        node.search_text = search_key(node.label + " " + node.badge + " " + node.meta);
        if (!node.parent_id.empty()) {
            if (auto* p = model.find_mut(node.parent_id)) {
                p->child_ids.push_back(id);
            }
        } else {
            model.root_ids.push_back(id);
        }
        model.index_by_id[id] = model.nodes.size();
        model.nodes.push_back(std::move(node));
        return id;
    };

    // Reverse dependency maps.
    std::map<std::string, std::vector<std::string>> target_used_by;
    std::map<std::string, std::vector<std::string>> kit_used_by;
    std::map<std::string, std::vector<std::string>> dep_used_by;
    std::map<std::string, std::vector<std::string>> vendor_used_by;
    std::map<std::string, std::vector<std::string>> file_includes;
    std::map<std::string, std::vector<std::string>> file_included_by;

    std::set<std::string> vendor_ctargets;
    for (const auto& v : config.value("vendors", Json::array())) {
        vendor_ctargets.insert(v.at("cmakeTarget").get<std::string>());
    }
    std::map<std::string, std::string> imported_to_port;
    for (const auto& d : config.value("dependencies", Json::array())) {
        for (const auto& imp : d.value("targets", Json::array())) {
            imported_to_port[imp.get<std::string>()] = d.at("port").get<std::string>();
        }
    }

    for (const auto& t : config.at("targets")) {
        const auto tname = t.at("name").get<std::string>();
        for (const auto& l : t.at("links")) {
            const auto lname = l.get<std::string>();
            target_used_by[lname].push_back(tname);
            if (imported_to_port.contains(lname)) {
                auto& vec = dep_used_by[imported_to_port.at(lname)];
                if (std::find(vec.begin(), vec.end(), tname) == vec.end()) vec.push_back(tname);
            }
            if (vendor_ctargets.contains(lname)) {
                for (const auto& v : config.value("vendors", Json::array())) {
                    if (v.at("cmakeTarget") == lname) {
                        auto& vec = vendor_used_by[v.at("name").get<std::string>()];
                        if (std::find(vec.begin(), vec.end(), tname) == vec.end()) vec.push_back(tname);
                    }
                }
            }
        }
    }
    for (const auto& k : config.value("kits", Json::array())) {
        const auto kname = k.at("name").get<std::string>();
        for (const auto& dk : k.value("depends", Json::array())) {
            kit_used_by[dk.get<std::string>()].push_back(kname);
        }
    }
    if (show_files) {
        for (const auto& f : config.value("files", Json::array())) {
            const auto fp = f.at("path").get<std::string>();
            const auto incs = scan_direct_includes(root, config, f);
            file_includes[fp] = incs;
            for (const auto& inc : incs) file_included_by[inc].push_back(fp);
        }
    }

    const auto proj_ns = config.at("namespace").get<std::string>();

    std::vector<Json> app_targets, lib_targets, test_targets;
    for (const auto& t : config.at("targets")) {
        if (t.value("test", false)) test_targets.push_back(t);
        else if (t.at("kind") == "EXECUTABLE") app_targets.push_back(t);
        else lib_targets.push_back(t);
    }

    auto populate_target_group = [&](const std::string& group_id, const std::string& group_label,
                                     const std::vector<Json>& group_targets, bool default_expanded) {
        if (group_targets.empty()) return;
        TreeNode g;
        g.id = group_id;
        g.label = group_label;
        g.meta = "(" + std::to_string(group_targets.size()) + ")";
        g.kind = TreeNodeKind::Group;
        g.expanded = default_expanded;
        g.depth = 0;
        add_node(std::move(g));

        for (const auto& t : group_targets) {
            const auto tname = t.at("name").get<std::string>();
            const auto kind = t.at("kind").get<std::string>();
            const auto cm_name = detail::cmake_target_name(config, t);
            const auto root_dir = t.value("root", std::string());
            TreeNode tn;
            tn.id = "target:" + tname;
            tn.parent_id = group_id;
            tn.label = tname;
            tn.badge = t.value("test", false) ? "TEST" : (kind == "EXECUTABLE" ? "EXE" : kind);
            tn.meta = root_dir.empty() ? "." : root_dir;
            tn.kind = TreeNodeKind::Target;
            tn.expanded = (group_targets.size() <= 4 && !t.value("test", false));
            tn.depth = 1;
            tn.focus_target = tname;
            tn.inspector_fields.push_back({"Logical target", tname});
            tn.inspector_fields.push_back({"Kind", kind});
            if (kind != "EXECUTABLE") {
                tn.inspector_fields.push_back({"CMake target", cm_name});
                tn.inspector_fields.push_back({"CMake alias", proj_ns + "::" + tname});
            }
            tn.inspector_fields.push_back({"Namespace", t.at("namespace").get<std::string>()});
            tn.inspector_fields.push_back({"Root", root_dir.empty() ? "." : root_dir});
            if (const auto defs = t.value("defines", Json::array()); !defs.empty()) {
                tn.inspector_fields.push_back({"Defines", join_csv(defs)});
            }
            if (const auto pch = t.value("pch", Json::array()); !pch.empty()) {
                tn.inspector_fields.push_back({"PCH", join_csv(pch)});
            }
            if (const auto assets = t.value("assets", Json::array()); !assets.empty()) {
                tn.inspector_fields.push_back({"Assets", join_csv(assets)});
            }
            for (const auto& l : t.at("links")) tn.uses.push_back(l.get<std::string>());
            if (target_used_by.contains(tname)) tn.used_by = target_used_by.at(tname);
            add_node(std::move(tn));

            // Kits under target
            for (const auto& k : config.value("kits", Json::array())) {
                if (k.at("target") != tname) continue;
                const auto kname = k.at("name").get<std::string>();
                const auto vis = k.at("visibility").get<std::string>();
                TreeNode kn;
                kn.id = "kit:" + kname;
                kn.parent_id = "target:" + tname;
                kn.label = kname;
                kn.badge = vis;
                kn.meta = k.value("template", false) ? "template" : kit_dir_summary(t, k);
                kn.kind = TreeNodeKind::Kit;
                kn.expanded = false;
                kn.depth = 2;
                kn.focus_target = tname;
                kn.focus_kit = kname;
                kn.inspector_fields.push_back({"Kit", kname});
                kn.inspector_fields.push_back({"Owner target", tname});
                kn.inspector_fields.push_back({"Visibility", vis});
                kn.inspector_fields.push_back({"Namespace", k.at("namespace").get<std::string>()});
                kn.inspector_fields.push_back({"Path", kit_dir_summary(t, k)});
                if (k.value("template", false)) {
                    kn.inspector_fields.push_back({"Template", "Header-only kit"});
                }
                for (const auto& dk : k.value("depends", Json::array()))
                    kn.uses.push_back("kit " + dk.get<std::string>());
                for (const auto& pkg : k.value("packages", Json::array()))
                    kn.uses.push_back("vcpkg " + pkg.get<std::string>());
                for (const auto& vn : k.value("vendors", Json::array()))
                    kn.uses.push_back("vendor " + vn.get<std::string>());
                if (kit_used_by.contains(kname)) {
                    for (const auto& caller : kit_used_by.at(kname)) {
                        kn.used_by.push_back("kit " + caller);
                    }
                }
                add_node(std::move(kn));

                for (const auto& cls : config.value("classes", Json::array())) {
                    if (cls.at("target") != tname || cls.at("kit") != kname) continue;
                    const auto cname = cls.at("name").get<std::string>();
                    TreeNode cn;
                    cn.id = "class:" + tname + ":" + kname + ":" + cname;
                    cn.parent_id = "kit:" + kname;
                    cn.label = cname;
                    cn.badge = cls.value("template", false) ? "template" : "class";
                    cn.meta = cls.at("header").get<std::string>();
                    cn.kind = TreeNodeKind::Class;
                    cn.depth = 3;
                    cn.focus_target = tname;
                    cn.focus_kit = kname;
                    cn.inspector_fields.push_back({"Class", cname});
                    cn.inspector_fields.push_back({"Target / Kit", tname + " / " + kname});
                    cn.inspector_fields.push_back({"Visibility", cls.at("visibility").get<std::string>()});
                    cn.inspector_fields.push_back({"Header", cls.at("header").get<std::string>()});
                    if (!cls.value("source", std::string()).empty())
                        cn.inspector_fields.push_back({"Source", cls.at("source").get<std::string>()});
                    if (cls.value("template", false)) {
                        cn.inspector_fields.push_back({"Template params", cls.value("templateParams", std::string("typename T"))});
                    }
                    add_node(std::move(cn));
                }

                if (show_files) {
                    for (const auto& f : config.value("files", Json::array())) {
                        if (f.at("target") != tname || f.at("kit") != kname) continue;
                        const auto fp = f.at("path").get<std::string>();
                        TreeNode fn;
                        fn.id = "file:" + fp;
                        fn.parent_id = "kit:" + kname;
                        fn.label = fs::path(fp).filename().generic_string();
                        fn.badge = f.at("visibility").get<std::string>();
                        fn.meta = fp;
                        fn.kind = TreeNodeKind::File;
                        fn.depth = 3;
                        fn.focus_target = tname;
                        fn.focus_kit = kname;
                        fn.inspector_fields.push_back({"File", fp});
                        fn.inspector_fields.push_back({"Target / Kit", tname + " / " + kname});
                        fn.inspector_fields.push_back({"Visibility", f.at("visibility").get<std::string>()});
                        if (file_includes.contains(fp)) fn.includes = file_includes.at(fp);
                        if (file_included_by.contains(fp)) fn.included_by = file_included_by.at(fp);
                        add_node(std::move(fn));
                    }
                }
            }

            // Target-level classes (no kit)
            for (const auto& cls : config.value("classes", Json::array())) {
                if (cls.at("target") != tname || !cls.at("kit").get<std::string>().empty()) continue;
                const auto cname = cls.at("name").get<std::string>();
                TreeNode cn;
                cn.id = "class:" + tname + "::" + cname;
                cn.parent_id = "target:" + tname;
                cn.label = cname;
                cn.badge = cls.value("template", false) ? "template" : "class";
                cn.meta = cls.at("header").get<std::string>();
                cn.kind = TreeNodeKind::Class;
                cn.depth = 2;
                cn.focus_target = tname;
                cn.inspector_fields.push_back({"Class", cname});
                cn.inspector_fields.push_back({"Target", tname});
                cn.inspector_fields.push_back({"Visibility", cls.at("visibility").get<std::string>()});
                cn.inspector_fields.push_back({"Header", cls.at("header").get<std::string>()});
                if (!cls.value("source", std::string()).empty())
                    cn.inspector_fields.push_back({"Source", cls.at("source").get<std::string>()});
                add_node(std::move(cn));
            }

            // Target-level files (no kit)
            if (show_files) {
                for (const auto& f : config.value("files", Json::array())) {
                    if (f.at("target") != tname || !f.at("kit").get<std::string>().empty()) continue;
                    const auto fp = f.at("path").get<std::string>();
                    TreeNode fn;
                    fn.id = "file:" + fp;
                    fn.parent_id = "target:" + tname;
                    fn.label = fs::path(fp).filename().generic_string();
                    fn.badge = f.at("visibility").get<std::string>();
                    fn.meta = fp;
                    fn.kind = TreeNodeKind::File;
                    fn.depth = 2;
                    fn.focus_target = tname;
                    fn.inspector_fields.push_back({"File", fp});
                    fn.inspector_fields.push_back({"Target", tname});
                    fn.inspector_fields.push_back({"Visibility", f.at("visibility").get<std::string>()});
                    if (file_includes.contains(fp)) fn.includes = file_includes.at(fp);
                    if (file_included_by.contains(fp)) fn.included_by = file_included_by.at(fp);
                    add_node(std::move(fn));
                }
            }

            // Test cases under target
            for (const auto& tc : config.value("testCases", Json::array())) {
                if (tc.at("target") != tname) continue;
                const auto tc_name = tc.at("name").get<std::string>();
                TreeNode tcn;
                tcn.id = "test:" + tc_name;
                tcn.parent_id = "target:" + tname;
                tcn.label = tc_name;
                tcn.badge = "TEST";
                tcn.meta = tc.value("enabled", true) ? "enabled" : "disabled";
                tcn.kind = TreeNodeKind::Test;
                tcn.depth = 2;
                tcn.focus_target = tname;
                tcn.inspector_fields.push_back({"Test case", tc_name});
                tcn.inspector_fields.push_back({"Tested target", tname});
                tcn.inspector_fields.push_back({"Type", tc.at("type").get<std::string>()});
                tcn.inspector_fields.push_back({"Enabled", tc.value("enabled", true) ? "Yes" : "No"});
                if (!tc.value("runner", std::string()).empty()) {
                    tcn.inspector_fields.push_back({"Runner", tc.at("runner").get<std::string>()});
                }
                add_node(std::move(tcn));
            }
        }
    };

    populate_target_group("group:apps", "Apps", app_targets, true);
    populate_target_group("group:libs", "Libraries", lib_targets, true);
    populate_target_group("group:tests", "Test Runners", test_targets, false);

    // Dependencies (vcpkg)
    if (const auto deps = config.value("dependencies", Json::array()); !deps.empty()) {
        TreeNode g;
        g.id = "group:deps";
        g.label = "Dependencies (vcpkg)";
        g.meta = "(" + std::to_string(deps.size()) + ")";
        g.kind = TreeNodeKind::Group;
        g.expanded = true;
        g.depth = 0;
        add_node(std::move(g));
        for (const auto& d : deps) {
            const auto port = d.at("port").get<std::string>();
            TreeNode dn;
            dn.id = "dep:" + port;
            dn.parent_id = "group:deps";
            dn.label = port;
            dn.badge = "vcpkg";
            dn.meta = join_csv(d.value("targets", Json::array()));
            dn.kind = TreeNodeKind::Dependency;
            dn.depth = 1;
            dn.inspector_fields.push_back({"Port", port});
            dn.inspector_fields.push_back({"Package", d.value("package", std::string())});
            dn.inspector_fields.push_back({"Imported targets", join_csv(d.value("targets", Json::array()))});
            dn.inspector_fields.push_back({"Mode", d.value("mode", std::string("CONFIG"))});
            if (dep_used_by.contains(port)) dn.used_by = dep_used_by.at(port);
            add_node(std::move(dn));
        }
    }

    // Vendors (third_party)
    if (const auto vendors = config.value("vendors", Json::array()); !vendors.empty()) {
        TreeNode g;
        g.id = "group:vendors";
        g.label = "Vendors (local / SDK)";
        g.meta = "(" + std::to_string(vendors.size()) + ")";
        g.kind = TreeNodeKind::Group;
        g.expanded = true;
        g.depth = 0;
        add_node(std::move(g));
        for (const auto& v : vendors) {
            const auto vname = v.at("name").get<std::string>();
            TreeNode vn;
            vn.id = "vendor:" + vname;
            vn.parent_id = "group:vendors";
            vn.label = vname;
            vn.badge = "vendor";
            vn.meta = v.at("type").get<std::string>() + " -> " + v.at("cmakeTarget").get<std::string>();
            vn.kind = TreeNodeKind::Vendor;
            vn.depth = 1;
            vn.inspector_fields.push_back({"Vendor", vname});
            vn.inspector_fields.push_back({"Type", v.at("type").get<std::string>()});
            vn.inspector_fields.push_back({"CMake target", v.at("cmakeTarget").get<std::string>()});
            if (v.contains("sourceDir") && !v.at("sourceDir").get<std::string>().empty())
                vn.inspector_fields.push_back({"Source dir", v.at("sourceDir").get<std::string>()});
            if (v.contains("prefixDir") && !v.at("prefixDir").get<std::string>().empty())
                vn.inspector_fields.push_back({"Prefix dir", v.at("prefixDir").get<std::string>()});
            if (vendor_used_by.contains(vname)) vn.used_by = vendor_used_by.at(vname);
            add_node(std::move(vn));
        }
    }

    return model;
}

void run_interactive_tree(const fs::path& root, const Json& config, bool show_files,
                          const std::string& initial_focus_target,
                          const std::string& initial_focus_kit,
                          const std::string& default_dump_name,
                          const std::function<std::string()>& static_diagram_fn) {
    auto model = build_tree_model(root, config, show_files);
    auto screen = ScreenInteractive::Fullscreen();

    std::string filter_text;
    std::string focus_target = initial_focus_target;
    std::string focus_kit = initial_focus_kit;
    std::string status_toast;
    bool toast_is_error = false;
    bool search_focused = false;
    int selected_row = 0;
    int tree_scroll = 0;
    int inspector_scroll = 0;

    std::vector<std::size_t> visible;
    auto refresh_visible = [&] {
        visible = model.visible_indices(filter_text, focus_target, focus_kit);
        if (visible.empty()) {
            selected_row = 0;
            tree_scroll = 0;
        } else {
            selected_row = std::clamp(selected_row, 0, static_cast<int>(visible.size()) - 1);
        }
    };
    refresh_visible();

    InputOption search_opt;
    search_opt.multiline = false;
    search_opt.placeholder = "Press / to filter targets, kits, classes...";
    search_opt.on_change = [&] {
        status_toast.clear();
        refresh_visible();
    };
    auto search_input = Input(&filter_text, search_opt);

    const BorderStyle bstyle = terminal::supports_unicode() ? ROUNDED : LIGHT;

    struct RowBounds {
        int row_index{};
        Box box;
    };
    std::deque<RowBounds> rendered_rows;
    Box tree_pane_box;
    Box inspector_pane_box;

    auto render_tree_pane = [&] {
        rendered_rows.clear();
        if (visible.empty()) {
            return vbox({
                text("  No nodes match the current filter/focus.") | color(Color::Yellow),
                text("  Press Esc to clear filter or f to exit focus mode.") | color(Color::GrayDark),
            }) | flex;
        }
        const int max_rows = std::max(8, screen.dimy() - 9);
        if (selected_row < tree_scroll) tree_scroll = selected_row;
        if (selected_row >= tree_scroll + max_rows) tree_scroll = selected_row - max_rows + 1;
        tree_scroll = std::clamp(tree_scroll, 0, std::max(0, static_cast<int>(visible.size()) - max_rows));
        const int end_row = std::min(static_cast<int>(visible.size()), tree_scroll + max_rows);

        Elements rows;
        for (int r = tree_scroll; r < end_row; ++r) {
            const auto& n = model.nodes[visible[static_cast<std::size_t>(r)]];
            const bool is_sel = (r == selected_row);
            std::string indent;
            for (int d = 0; d < n.depth; ++d) {
                indent += terminal::supports_unicode() ? "│ " : "| ";
            }
            const bool expandable = !n.child_ids.empty();
            const std::string arrow = expandable
                ? (n.expanded ? std::string(terminal::icon_expanded()) + " "
                              : std::string(terminal::icon_collapsed()) + " ")
                : "  ";

            Elements cols;
            cols.push_back(text(indent) | color(Color::GrayDark));
            cols.push_back(text(arrow) | color(is_sel ? Color::CyanLight : Color::GrayLight));
            cols.push_back(text(n.label) | (is_sel || n.kind == TreeNodeKind::Group ? bold : nothing) |
                           color(is_sel ? Color::CyanLight : node_label_color(n.kind)));
            if (!n.badge.empty()) {
                cols.push_back(text(" [" + n.badge + "]") | color(badge_color(n.badge)));
            }
            if (!n.meta.empty()) {
                cols.push_back(text("  " + n.meta) | color(Color::GrayDark));
            }
            Element row_el = hbox(std::move(cols)) | xflex;
            if (is_sel) {
                row_el = row_el | bgcolor(Color::RGB(30, 48, 68));
            }
            rendered_rows.push_back({r, Box()});
            row_el = row_el | reflect(rendered_rows.back().box);
            rows.push_back(std::move(row_el));
        }
        if (static_cast<int>(visible.size()) > max_rows) {
            rows.push_back(filler());
            rows.push_back(text("  " + std::to_string(tree_scroll + 1) + "-" +
                                std::to_string(end_row) + " / " + std::to_string(visible.size())) |
                           color(Color::GrayDark));
        }
        return vbox(std::move(rows)) | flex | reflect(tree_pane_box);
    };

    auto render_inspector = [&] {
        if (visible.empty()) {
            return text("No selection.") | color(Color::GrayDark) | flex;
        }
        const auto& n = model.nodes[visible[static_cast<std::size_t>(selected_row)]];
        Elements lines;
        lines.push_back(hbox({
            text(n.label) | bold | color(node_label_color(n.kind)),
            n.badge.empty() ? text("") : text(" [" + n.badge + "]") | color(badge_color(n.badge)) | bold,
        }));
        lines.push_back(separator());

        for (const auto& [k, v] : n.inspector_fields) {
            lines.push_back(hbox({
                text(k + ": ") | color(Color::GrayLight) | dim,
                paragraph(v) | color(Color::White),
            }));
        }

        if (!n.uses.empty()) {
            lines.push_back(separatorEmpty());
            lines.push_back(text("Uses (" + std::to_string(n.uses.size()) + ")") | bold | color(Color::Cyan));
            for (const auto& u : n.uses) {
                lines.push_back(text("  " + std::string(terminal::icon_hint()) + " " + u) | color(Color::CyanLight));
            }
        }
        if (!n.used_by.empty()) {
            lines.push_back(separatorEmpty());
            lines.push_back(text("Used By (" + std::to_string(n.used_by.size()) + ")") | bold | color(Color::Green));
            for (const auto& u : n.used_by) {
                lines.push_back(text("  " + std::string(terminal::supports_unicode() ? "← " : "<- ") + u) |
                                color(Color::GreenLight));
            }
        }
        if (!n.includes.empty()) {
            lines.push_back(separatorEmpty());
            lines.push_back(text("Direct #includes (" + std::to_string(n.includes.size()) + ")") | bold | color(Color::BlueLight));
            for (const auto& inc : n.includes) {
                lines.push_back(text("  " + inc) | color(Color::GrayLight));
            }
        }
        if (!n.included_by.empty()) {
            lines.push_back(separatorEmpty());
            lines.push_back(text("Included By (" + std::to_string(n.included_by.size()) + ")") | bold | color(Color::Yellow));
            for (const auto& inc : n.included_by) {
                lines.push_back(text("  " + inc) | color(Color::YellowLight));
            }
        }
        if (n.kind == TreeNodeKind::Group) {
            lines.push_back(separatorEmpty());
            lines.push_back(text("Contains " + std::to_string(n.child_ids.size()) + " item(s).") | color(Color::GrayLight));
            lines.push_back(text("Press Enter/Space or click to toggle.") | color(Color::GrayDark));
        }

        const int view_h = std::max(6, screen.dimy() - 9);
        inspector_scroll = std::clamp(inspector_scroll, 0, std::max(0, static_cast<int>(lines.size()) - view_h));
        if (inspector_scroll > 0 && inspector_scroll < static_cast<int>(lines.size())) {
            lines.erase(lines.begin(), lines.begin() + inspector_scroll);
        }
        return vbox(std::move(lines)) | flex | reflect(inspector_pane_box);
    };

    auto container = Container::Vertical({search_input});
    auto renderer = Renderer(container, [&] {
        Elements header_items;
        header_items.push_back(text(" cmint tree ") | bold | bgcolor(Color::Cyan) | color(Color::Black));
        header_items.push_back(text("  " + model.project_name + " (C++" + std::to_string(model.cpp_standard) + ")") |
                               bold | color(Color::White));
        if (!focus_kit.empty()) {
            header_items.push_back(text("  [Focus kit: " + focus_kit + "]") | bold | color(Color::Yellow));
        } else if (!focus_target.empty()) {
            header_items.push_back(text("  [Focus target: " + focus_target + "]") | bold | color(Color::Yellow));
        }
        header_items.push_back(filler());
        if (!status_toast.empty()) {
            header_items.push_back(text(status_toast + " ") | bold |
                                   color(toast_is_error ? Color::RedLight : Color::GreenLight));
        }

        auto search_bar = hbox({
            text(terminal::supports_unicode() ? " / " : " / ") | color(search_focused ? Color::Cyan : Color::GrayDark),
            search_input->Render() | flex,
            !filter_text.empty()
                ? text(" (" + std::to_string(visible.size()) + " rows) ") | color(Color::Yellow)
                : text(""),
        }) | borderStyled(bstyle, search_focused ? Color::Cyan : Color::GrayDark);

        auto tree_window = window(text(" Modules & Dependency Tree ") | bold | color(Color::CyanLight),
                                  render_tree_pane()) |
                           size(WIDTH, EQUAL, std::max(36, screen.dimx() * 58 / 100)) | flex;
        auto insp_window = window(text(" Inspector ") | bold | color(Color::GreenLight),
                                  render_inspector()) | flex;

        auto footer = text(" ↑↓/j/k/Mouse navigate · Enter/Click toggle · / filter · f focus · e/c expand/collapse all · s save · q quit ") |
                      color(Color::GrayLight) | bgcolor(Color::RGB(24, 30, 42));

        return vbox({
            hbox(std::move(header_items)),
            search_bar,
            hbox({std::move(tree_window), std::move(insp_window)}) | flex,
            std::move(footer),
        });
    });

    auto root_comp = CatchEvent(renderer, [&](Event event) {
        if (event == Event::CtrlC) {
            screen.Exit();
            return true;
        }
        if (event.is_mouse()) {
            const auto& m = event.mouse();
            if (m.button == Mouse::WheelUp) {
                if (inspector_pane_box.Contain(m.x, m.y)) {
                    inspector_scroll = std::max(0, inspector_scroll - 2);
                } else if (!visible.empty()) {
                    selected_row = std::max(0, selected_row - 1);
                    inspector_scroll = 0;
                }
                return true;
            }
            if (m.button == Mouse::WheelDown) {
                if (inspector_pane_box.Contain(m.x, m.y)) {
                    inspector_scroll += 2;
                } else if (!visible.empty()) {
                    selected_row = std::min(static_cast<int>(visible.size()) - 1, selected_row + 1);
                    inspector_scroll = 0;
                }
                return true;
            }
            if (m.button == Mouse::Left && m.motion == Mouse::Pressed) {
                for (const auto& rb : rendered_rows) {
                    if (rb.box.Contain(m.x, m.y)) {
                        search_focused = false;
                        if (rb.row_index == selected_row) {
                            model.toggle_expand(model.nodes[visible[static_cast<std::size_t>(selected_row)]].id);
                            refresh_visible();
                        } else {
                            selected_row = rb.row_index;
                            inspector_scroll = 0;
                        }
                        return true;
                    }
                }
            }
        }

        if (search_focused) {
            if (event == Event::Escape) {
                if (!filter_text.empty()) {
                    filter_text.clear();
                    refresh_visible();
                }
                search_focused = false;
                return true;
            }
            if (event == Event::Return) {
                search_focused = false;
                return true;
            }
            if (event == Event::ArrowDown && !visible.empty()) {
                selected_row = std::min(static_cast<int>(visible.size()) - 1, selected_row + 1);
                inspector_scroll = 0;
                return true;
            }
            if (event == Event::ArrowUp && !visible.empty()) {
                selected_row = std::max(0, selected_row - 1);
                inspector_scroll = 0;
                return true;
            }
            return false;
        }

        if (event == Event::Character('q') || event == Event::Escape) {
            if (!filter_text.empty()) {
                filter_text.clear();
                refresh_visible();
                return true;
            }
            if (!focus_target.empty() || !focus_kit.empty()) {
                focus_target.clear();
                focus_kit.clear();
                refresh_visible();
                return true;
            }
            screen.Exit();
            return true;
        }
        if (event == Event::Character('/')) {
            search_focused = true;
            search_input->TakeFocus();
            return true;
        }
        if (event == Event::ArrowUp || event == Event::Character('k')) {
            if (!visible.empty()) {
                selected_row = std::max(0, selected_row - 1);
                inspector_scroll = 0;
            }
            return true;
        }
        if (event == Event::ArrowDown || event == Event::Character('j')) {
            if (!visible.empty()) {
                selected_row = std::min(static_cast<int>(visible.size()) - 1, selected_row + 1);
                inspector_scroll = 0;
            }
            return true;
        }
        if (event == Event::Return || event == Event::Character(' ')) {
            if (!visible.empty()) {
                model.toggle_expand(model.nodes[visible[static_cast<std::size_t>(selected_row)]].id);
                refresh_visible();
            }
            return true;
        }
        if (event == Event::ArrowRight || event == Event::Character('l')) {
            if (!visible.empty()) {
                if (auto* n = model.find_mut(model.nodes[visible[static_cast<std::size_t>(selected_row)]].id)) {
                    if (!n->child_ids.empty() && !n->expanded) {
                        n->expanded = true;
                        refresh_visible();
                    }
                }
            }
            return true;
        }
        if (event == Event::ArrowLeft || event == Event::Character('h')) {
            if (!visible.empty()) {
                const auto cur_id = model.nodes[visible[static_cast<std::size_t>(selected_row)]].id;
                if (auto* n = model.find_mut(cur_id)) {
                    if (n->expanded && !n->child_ids.empty()) {
                        n->expanded = false;
                        refresh_visible();
                    } else if (!n->parent_id.empty()) {
                        const auto pid = n->parent_id;
                        for (std::size_t i = 0; i < visible.size(); ++i) {
                            if (model.nodes[visible[i]].id == pid) {
                                selected_row = static_cast<int>(i);
                                inspector_scroll = 0;
                                break;
                            }
                        }
                    }
                }
            }
            return true;
        }
        if (event == Event::Character('e')) {
            model.set_all_expanded(true);
            refresh_visible();
            return true;
        }
        if (event == Event::Character('c')) {
            model.set_all_expanded(false);
            refresh_visible();
            return true;
        }
        if (event == Event::Character('f')) {
            if (!visible.empty()) {
                const auto& n = model.nodes[visible[static_cast<std::size_t>(selected_row)]];
                if (!focus_target.empty() || !focus_kit.empty()) {
                    focus_target.clear();
                    focus_kit.clear();
                    status_toast = "Focus cleared";
                    toast_is_error = false;
                } else if (!n.focus_kit.empty()) {
                    focus_kit = n.focus_kit;
                    status_toast = "Focused kit: " + focus_kit;
                    toast_is_error = false;
                } else if (!n.focus_target.empty()) {
                    focus_target = n.focus_target;
                    status_toast = "Focused target: " + focus_target;
                    toast_is_error = false;
                }
                selected_row = 0;
                refresh_visible();
            }
            return true;
        }
        if (event == Event::Character('s')) {
            try {
                const auto out_path = root / default_dump_name;
                write_static_diagram(out_path, static_diagram_fn());
                status_toast = std::string(terminal::icon_ok()) + " Saved " + default_dump_name;
                toast_is_error = false;
            } catch (const std::exception& err) {
                status_toast = std::string(terminal::icon_err()) + " " + err.what();
                toast_is_error = true;
            }
            return true;
        }
        return true;
    });

    screen.Loop(root_comp);
}

} // namespace cmint::tui
