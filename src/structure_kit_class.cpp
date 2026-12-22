#include "structure_internal.hpp"

#include <algorithm>
#include <regex>
#include <set>

namespace cmint::structure_detail {
using detail::require;

void apply_kit_entity(StructureContext& ctx, const std::string& action, const std::vector<std::string>& names) {
    auto& c = ctx.c;
    const auto& opts = ctx.opts;
    const bool yes = ctx.yes;
    const std::string name = names.empty() ? std::string{} : names.front();
    const bool batch = names.size() > 1;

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
        if (header_only_target) {
            require(!opts.contains("template") || opts.at("template").get<bool>(),
                    "INTERFACE library kits must be templates");
        }
        const bool templated = header_only_target ? true :
            opts.contains("template") ? opts.at("template").get<bool>() :
            (!yes && confirm("Template kit (header only; no implementation file)", false,
                             "Skips generating a .cxx/.cpp file; new classes added to this kit default to header-only templates."));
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
            const auto stem = kit_entry_stem(kname);
            const auto path = file_base(t, visibility, kname) + stem + header_extension(c);
            add_file(c, path, owner, visibility, kname);
            ctx.reserve(path, guarded_header(c, path, "namespace " + ns + " {\n}\n"));
            if (!templated) {
                const auto source = source_base(t, visibility, kname) + stem + source_extension(c);
                const auto include = visibility == "public"
                    ? include_prefix(t) + "/" + kname + "/" + stem + header_extension(c)
                    : stem + header_extension(c);
                add_file(c, source, owner, visibility, kname);
                ctx.reserve(source, owned_source_banner() + "#include " + (visibility == "public" ? "<" : "\"") +
                                        include + (visibility == "public" ? ">\n\n" : "\"\n\n") +
                                        "namespace " + ns + " {\n}\n");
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
            if (!force && (yes || is_json_mode())) {
                throw CmintError(
                    ErrorCode::Conflict,
                    "Kit '" + dep_kit_links.front().second +
                        "' is still depended on by kit '" + dep_kit_links.front().first +
                        "'; edit its --depends first, or pass --force to unlink and remove anyway");
            }
            for (const auto& [other_k, dep_k] : dep_kit_links) {
                ctx.structural_remove_warnings.push_back(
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
            ctx.erase_files([&](const Json& f) { return f.at("kit") == kname; }, force);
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
        const auto renamed = choose(opts, "name", "Kit name", name, ctx.edit_yes("name"));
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
            ctx.old_class = old_kit_ns;
            ctx.new_class = next_ns;
            ctx.is_namespace_rename = true;
            kit["namespace"] = next_ns;
            for (const auto& other_t : c.at("targets")) {
                const auto ons = other_t.at("namespace").get<std::string>();
                if (ons.starts_with(ctx.old_class + "::")) ctx.protected_ns_prefixes.push_back(ons);
            }
            for (const auto& other_k : c.at("kits")) {
                if (other_k.at("name") == name) continue;
                const auto kns = other_k.at("namespace").get<std::string>();
                if (kns.starts_with(ctx.old_class + "::")) ctx.protected_ns_prefixes.push_back(kns);
            }
        }
        const auto old_vis = kit.at("visibility").get<std::string>();
        const auto visibility = select_visibility(c, owner, opts, ctx.edit_yes("visibility"), old_vis);
        const auto before_hdr = file_base(t, old_vis, name);
        const auto after_hdr = file_base(t, visibility, renamed);
        const auto before_src = source_base(t, old_vis, name);
        const auto after_src = source_base(t, visibility, renamed);
        kit["name"] = renamed;
        kit["visibility"] = visibility;
        if (t.at("kind") == "INTERFACE") {
            require(!opts.contains("template") || opts.at("template").get<bool>(),
                    "INTERFACE library kits must be templates");
            kit["template"] = true;
        } else if (opts.contains("template")) {
            kit["template"] = opts.at("template").get<bool>();
        } else if (!yes && opts.empty()) {
            kit["template"] = confirm("Template kit (new classes default to templates)",
                                      kit.value("template", false));
        }
        const auto old_stem = kit_entry_stem(name);
        const auto new_stem = kit_entry_stem(renamed);
        for (auto& f : c["files"]) {
            if (f.at("kit") != name) continue;
            const auto p = f.at("path").get<std::string>();
            f["kit"] = renamed;
            f["visibility"] = visibility;
            const bool can_rename_entry = (renamed != name) && !is_class_owned_file(ctx.old, p);
            if (implementation(p)) {
                if (p.starts_with(before_src)) {
                    auto rel = p.substr(before_src.size());
                    if (can_rename_entry) rel = rename_entry_leaf(rel, old_stem, new_stem);
                    ctx.move(p, after_src + rel);
                }
            } else {
                if (p.starts_with(before_hdr)) {
                    auto rel = p.substr(before_hdr.size());
                    if (can_rename_entry) rel = rename_entry_leaf(rel, old_stem, new_stem);
                    ctx.move(p, after_hdr + rel);
                }
            }
        }
        for (auto& cls : c["classes"]) {
            if (cls.at("kit") != name) continue;
            if (visibility != old_vis && !cls.value("template", false) && t.at("kind") != "EXECUTABLE") {
                const auto hdr = cls.at("header").get<std::string>();
                const auto full_hdr = project_path(ctx.root, hdr);
                if (fs::is_regular_file(full_hdr)) {
                    const auto orig_h = read_text(full_hdr);
                    if (!ctx.expected_sources.contains(hdr)) ctx.expected_sources[hdr] = orig_h;
                    const auto updated_h = change_class_export(
                        orig_h, cls, t, visibility == "public", header_extension(c));
                    if (updated_h != orig_h) ctx.changes[hdr] = updated_h;
                }
            }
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
}

void apply_class_entity(StructureContext& ctx, const std::string& action, const std::vector<std::string>& names) {
    auto& c = ctx.c;
    const auto& opts = ctx.opts;
    const bool yes = ctx.yes;
    const std::string name = names.empty() ? std::string{} : names.front();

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
        if (t.at("kind") == "INTERFACE") {
            require(!opts.contains("template") || opts.at("template").get<bool>(),
                    "INTERFACE library classes must be templates");
        }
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
                : (!yes && confirm("Split template implementation into a separate .tpp file", false,
                                   "Places out-of-line template definitions in a sibling .tpp file #included at the end of the header."));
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
                : source_base(t, visibility, kit) + base + source_extension(c);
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
            ctx.reserve(header, guarded_header(c, header, content));
            if (!templated) {
                add_file(c, source, owner, visibility, kit);
                const auto include =
                    visibility == "public"
                        ? include_prefix(t) + "/" + (kit.empty() ? "" : kit + "/") + base + header_extension(c)
                        : fs::path(header)
                              .lexically_relative(fs::path(source).parent_path())
                              .generic_string();
                ctx.reserve(source, owned_source_banner() + "#include " + (visibility == "public" ? "<" : "\"") +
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
                ctx.reserve(source, guarded_header(c, source, tpp_body));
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
        const bool force = opts.value("force", false);
        for (const auto& cls_name : names) {
            auto& cls = find_entry(c["classes"], "name", cls_name);
            const auto header = cls.at("header").get<std::string>(),
                       source = cls.at("source").get<std::string>();
            ctx.erase_files([&](const Json& f) { return f.at("path") == header || f.at("path") == source; }, force);
            auto& classes = c["classes"];
            classes.erase(std::remove_if(classes.begin(), classes.end(),
                                         [&](const Json& e) { return e.at("name") == cls_name; }),
                          classes.end());
        }
    } else {
        auto& cls = find_entry(c["classes"], "name", name);
        const auto renamed = choose(opts, "name", "New class name", name, ctx.edit_yes("name"));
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
            require(fs::is_regular_file(project_path(ctx.root, orig_header)),
                    "Registered file missing: " + orig_header, ErrorCode::NotFound);
            auto htext = read_text(project_path(ctx.root, orig_header));
            ctx.expected_sources[orig_header] = htext;
            if (want_template) {
                const auto tparams = normalize_template_params(
                    choose(opts, "templateParams", "Template parameters (inside template <...>)",
                           cls.value("templateParams", std::string("typename T")), ctx.edit_yes("templateParams"), {},
                           [](const std::string& v) { (void)normalize_template_params(v); }));
                const bool split_tpp = opts.contains("splitTemplate")
                    ? opts.at("splitTemplate").get<bool>()
                    : (!ctx.edit_yes("splitTemplate") && confirm("Split template implementation into a separate .tpp file", false));
                if (!orig_source.empty()) {
                    ctx.erase_files([&](const Json& f) { return f.at("path") == orig_source; });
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
                    ctx.reserve(tpp, guarded_header(c, tpp, tpp_body));
                    append_tpp_include(htext, "#include \"" + base + ".tpp\"\n");
                    cls["source"] = tpp;
                    cls["splitTemplate"] = true;
                } else {
                    cls["source"] = "";
                    cls.erase("splitTemplate");
                }
                ctx.changes[orig_header] = htext;
            } else {
                // Template -> non-template conversion.
                if (!orig_source.empty()) {
                    const auto tpp_leaf = fs::path(orig_source).filename().generic_string();
                    const std::regex tpp_inc_re(
                        R"([ \t]*#[ \t]*include[ \t]*["<][^">]*)" + tpp_leaf + R"([">][ \t]*\r?\n?)");
                    htext = std::regex_replace(htext, tpp_inc_re, "");
                    ctx.erase_files([&](const Json& f) { return f.at("path") == orig_source; });
                }
                htext = strip_preceding_template_head(htext, name);
                if (visibility == "public") {
                    htext = change_class_export(htext, cls, t, true, header_extension(c));
                }
                const auto new_src = source_base(t, visibility, kit) + base + source_extension(c);
                add_file(c, new_src, owner, visibility, kit);
                const auto include =
                    visibility == "public"
                        ? include_prefix(t) + "/" + (kit.empty() ? "" : kit + "/") + base + header_extension(c)
                        : fs::path(orig_header)
                              .lexically_relative(fs::path(new_src).parent_path())
                              .generic_string();
                ctx.reserve(new_src, owned_source_banner() + "#include " + (visibility == "public" ? "<" : "\"") +
                                         include + (visibility == "public" ? ">\n\n" : "\"\n\n") + "namespace " +
                                         ns + " {\n" + name + "::" + name + "() = default;\n}\n");
                cls["template"] = false;
                cls["source"] = new_src;
                cls.erase("templateParams");
                cls.erase("splitTemplate");
                ctx.changes[orig_header] = htext;
            }
        } else if (want_template && (opts.contains("templateParams") || opts.contains("splitTemplate"))) {
            // Update templateParams and/or splitTemplate on an already-template class.
            require(fs::is_regular_file(project_path(ctx.root, orig_header)),
                    "Registered file missing: " + orig_header, ErrorCode::NotFound);
            auto htext = read_text(project_path(ctx.root, orig_header));
            ctx.expected_sources[orig_header] = htext;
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
                ctx.reserve(tpp, guarded_header(c, tpp, tpp_body));
                append_tpp_include(htext, "#include \"" + base + ".tpp\"\n");
                cls["source"] = tpp;
                cls["splitTemplate"] = true;
            } else if (was_split && !split_tpp) {
                const auto tpp_leaf = fs::path(orig_source).filename().generic_string();
                const std::regex tpp_inc_re(
                    R"([ \t]*#[ \t]*include[ \t]*["<][^">]*)" + tpp_leaf + R"([">][ \t]*\r?\n?)");
                htext = std::regex_replace(htext, tpp_inc_re, "");
                ctx.erase_files([&](const Json& f) { return f.at("path") == orig_source; });
                cls["source"] = "";
                cls.erase("splitTemplate");
            } else if (was_split && split_tpp && tparams != old_tparams &&
                       fs::is_regular_file(project_path(ctx.root, orig_source))) {
                auto stext = read_text(project_path(ctx.root, orig_source));
                ctx.expected_sources[orig_source] = stext;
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
                ctx.changes[orig_source] = stext;
            }
            ctx.changes[orig_header] = htext;
        }
        if (renamed != name) {
            ctx.old_class = name;
            ctx.new_class = renamed;
            cls["name"] = renamed;
            const auto header = cls.at("header").get<std::string>(),
                       source = cls.at("source").get<std::string>();
            ctx.move(header, (fs::path(header).parent_path() /
                              (snake(renamed) + fs::path(header).extension().string()))
                                 .generic_string());
            if (!source.empty())
                ctx.move(source, (fs::path(source).parent_path() /
                                  (snake(renamed) + fs::path(source).extension().string()))
                                     .generic_string());
        }
    }
}

} // namespace cmint::structure_detail
