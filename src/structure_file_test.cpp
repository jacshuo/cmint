#include "structure_internal.hpp"

#include <algorithm>
#include <iostream>
#include <regex>
#include <set>

namespace cmint::structure_detail {
using detail::require;
using detail::to_lower_copy;

namespace {

void check_test_runner_collision(const Json& c, const std::string& candidate,
                                 const std::string& current_runner = "") {
    for (const auto& t : c.at("targets")) {
        const auto tname = t.at("name").get<std::string>();
        const auto cm_name = detail::cmake_target_name(c, t);
        if ((tname == candidate || cm_name == candidate) && tname != current_runner) {
            throw CmintError(
                ErrorCode::Conflict,
                "Test name collides with existing target '" + tname +
                    "' (unit test runners use the test name as a CMake target)");
        }
    }
}

} // namespace

void apply_file_entity(StructureContext& ctx, const std::string& action, const std::vector<std::string>& names) {
    auto& c = ctx.c;
    const auto& opts = ctx.opts;
    const bool yes = ctx.yes;
    const std::string name = names.empty() ? std::string{} : names.front();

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
                auto candidates = source_files(ctx.root, t);
                // Only discover untracked disk files; never hijack already-registered files.
                std::erase_if(candidates, [&](const std::string& cand) {
                    return registered_lower.contains(to_lower_copy(cand));
                });
                if (!kit.empty()) {
                    std::erase_if(candidates, [&](const std::string& path) {
                        const auto expected_dir = implementation(path)
                            ? source_base(t, visibility, kit)
                            : file_base(t, visibility, kit);
                        return !path.starts_with(expected_dir);
                    });
                } else if (t.at("kind") == "EXECUTABLE") {
                    const auto src_dir = prefix(t) + "src/";
                    std::erase_if(candidates, [&](const std::string& path) {
                        return !path.starts_with(src_dir);
                    });
                } else {
                    const auto inc_dir = prefix(t) + "include/";
                    const auto int_dir = prefix(t) + "src/internal/";
                    const auto src_dir = prefix(t) + "src/";
                    std::erase_if(candidates, [&](const std::string& path) {
                        if (visibility == "internal") return !path.starts_with(int_dir);
                        if (implementation(path)) return !path.starts_with(src_dir) || path.starts_with(int_dir);
                        return !path.starts_with(inc_dir);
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
                       ? source_base(t, visibility, kit)
                       : file_base(t, visibility, kit)) + filename;
            add_file(c, path, owner, visibility, kit);
            registered_lower.insert(to_lower_copy(path));
            if (!fs::exists(project_path(ctx.root, path)))
                ctx.reserve(path, implementation(path) ? owned_source_banner() : guarded_header(c, path, ""));
        }
    } else if (action == "remove") {
        const bool force = opts.value("force", false);
        const auto paths = resolve_files(c, names, yes);
        for (const auto& path : paths) {
            if (!std::any_of(c.at("files").begin(), c.at("files").end(),
                             [&](const Json& f) { return f.at("path") == path; })) {
                continue;
            }
            std::string owning_cls_name;
            bool is_split_tpp = false;
            std::string cls_header, cls_source;
            for (const auto& cls : c.at("classes")) {
                if (cls.at("header") == path || cls.at("source") == path) {
                    owning_cls_name = cls.at("name").get<std::string>();
                    is_split_tpp = cls.value("template", false) && cls.at("source") == path;
                    cls_header = cls.at("header").get<std::string>();
                    cls_source = cls.at("source").get<std::string>();
                    break;
                }
            }
            if (!owning_cls_name.empty()) {
                if (!force) {
                    if (is_split_tpp) {
                        throw CmintError(
                            ErrorCode::ValidationError,
                            "Use remove class to remove a class's files together, or run 'cmint edit class " +
                                owning_cls_name + " --no-split-template' to detach the .tpp file (or pass --force)");
                    }
                    throw CmintError(
                        ErrorCode::ValidationError,
                        "Use remove class to remove a class's files together (or pass --force to remove class '" +
                            owning_cls_name + "' and its files)");
                }
                if (is_split_tpp) {
                    auto& cls = find_entry(c["classes"], "name", owning_cls_name);
                    const auto hdr_path = project_path(ctx.root, cls_header);
                    if (fs::is_regular_file(hdr_path)) {
                        const auto orig_h = read_text(hdr_path);
                        ctx.expected_sources[cls_header] = orig_h;
                        const auto tpp_leaf = fs::path(path).filename().generic_string();
                        const std::regex tpp_inc_re(
                            R"([ \t]*#[ \t]*include[ \t]*["<][^">]*)" + tpp_leaf + R"([">][ \t]*\r?\n?)");
                        const auto next_h = std::regex_replace(orig_h, tpp_inc_re, "");
                        if (next_h != orig_h) ctx.changes[cls_header] = next_h;
                    }
                    cls["source"] = "";
                    cls.erase("splitTemplate");
                    ctx.erase_files([&](const Json& f) { return f.at("path") == path; }, true);
                    ctx.structural_remove_warnings.push_back(
                        "class '" + owning_cls_name + "' split template '" + path + "' detached");
                } else {
                    ctx.erase_files([&](const Json& f) {
                        return f.at("path") == cls_header || f.at("path") == cls_source;
                    }, true);
                    auto& classes = c["classes"];
                    classes.erase(std::remove_if(classes.begin(), classes.end(),
                                                 [&](const Json& e) { return e.at("name") == owning_cls_name; }),
                                  classes.end());
                    ctx.structural_remove_warnings.push_back(
                        "class '" + owning_cls_name + "' owns '" + path + "' (removed class and its files)");
                }
                continue;
            }
            ctx.erase_files([&](const Json& f) { return f.at("path") == path; }, force);
        }
    } else {
        const auto path = resolve_file(c, name, yes);
        const auto& file_entry = find_entry(c["files"], "path", path);
        const auto& owner_t = target_ref(c, file_entry.at("target").get<std::string>());
        const auto new_name = normalize_source_path(choose(opts, "name", "New filename or path",
                                                           fs::path(path).filename().generic_string(), yes));
        const auto t_prefix = prefix(owner_t);
        const auto destination_path = [&]() {
            if (new_name.find('/') == std::string::npos)
                return (fs::path(path).parent_path() / new_name).generic_string();
            if (new_name.starts_with(t_prefix + "src/") || new_name.starts_with(t_prefix + "include/"))
                return new_name;
            return (fs::path(path).parent_path() / new_name).lexically_normal().generic_string();
        }();
        require(implementation(path) == implementation(destination_path),
                "Keep the header/implementation role when renaming");
        ctx.move(path, destination_path);
    }
}

void apply_test_entity(StructureContext& ctx, const std::string& action, const std::vector<std::string>& names) {
    auto& c = ctx.c;
    const auto& old = ctx.old;
    const auto& opts = ctx.opts;
    const bool yes = ctx.yes;
    const std::string name = names.empty() ? std::string{} : names.front();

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
            for (const auto& v : c.value("vendors", Json::array())) {
                const auto vname = to_lower_copy(v.at("name").get<std::string>());
                const auto tname = v.at("cmakeTarget").get<std::string>();
                const auto tlower = to_lower_copy(tname);
                if (tname.find("Catch2WithMain") != std::string::npos) {
                    catch2_target = tname;
                } else if (catch2_target.empty() &&
                           (vname == "catch2" || tlower.find("catch2") != std::string::npos)) {
                    catch2_target = tname;
                }
                if (tname.find("gtest_main") != std::string::npos) {
                    gtest_target = tname;
                } else if (gtest_target.empty() &&
                           (vname == "gtest" || tlower.find("gtest") != std::string::npos)) {
                    gtest_target = tname;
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
            if (framework == "catch2" && catch2_target.empty()) {
                const std::string warn = "Test '" + names.front() +
                    "' uses the catch2 template, but no catch2 dependency is configured yet; "
                    "run 'cmint deps add catch2' before building.";
                std::cout << "Warning: " << warn << '\n';
                record_warning(warn);
            } else if (framework == "gtest" && gtest_target.empty()) {
                const std::string warn = "Test '" + names.front() +
                    "' uses the gtest template, but no gtest dependency is configured yet; "
                    "run 'cmint deps add gtest' before building.";
                std::cout << "Warning: " << warn << '\n';
                record_warning(warn);
            }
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
            if (kind == "unit") check_test_runner_collision(c, test_name);
            c["testCases"].push_back(test_case(test_name, owner, kind == "unit" ? test_name : ""));
            if (kind == "unit") {
                auto runner = make_target(test_name, "EXECUTABLE",
                                          c.at("namespace").get<std::string>() + "::tests::" + identifier(test_name),
                                          "tests/" + test_name, base_links);
                runner["test"] = true;
                c["targets"].push_back(runner);
                const auto path = "tests/" + test_name + "/src/" + test_entry_stem(test_name) + source_extension(c);
                add_file(c, path, test_name);
                if (framework == "catch2") {
                    ctx.reserve(path, owned_source_banner() +
                                          "#include <catch2/catch_test_macros.hpp>\n\n"
                                          "TEST_CASE(\"" + test_name + " basic check\", \"[" + test_name + "]\") {\n"
                                          "    REQUIRE(1 + 1 == 2);\n"
                                          "}\n");
                } else if (framework == "gtest") {
                    ctx.reserve(path, owned_source_banner() +
                                          "#include <gtest/gtest.h>\n\n"
                                          "TEST(" + identifier(test_name) + ", BasicCheck) {\n"
                                          "    EXPECT_EQ(1 + 1, 2);\n"
                                          "}\n");
                } else {
                    ctx.reserve(path, owned_source_banner() + "int main() {\n    return 0;\n}\n");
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
        const bool force = opts.value("force", false);
        for (const auto& test_name : names) {
            auto& test = find_entry(c["testCases"], "name", test_name);
            const auto runner = test.at("runner").get<std::string>();
            if (!runner.empty()) {
                ctx.erase_files([&](const Json& f) { return f.at("target") == runner; }, force);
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
        const auto owner = choose(opts, "target", "Tested target", test.at("target"), ctx.edit_yes("target"), subjects);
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
            prune_target_kit_links(c, runner);
        }
        const auto renamed = choose(opts, "name", "Test name", name, ctx.edit_yes("name"));
        if (renamed != name) {
            if (!runner.empty()) check_test_runner_collision(c, renamed, runner);
            test["name"] = renamed;
            if (!runner.empty()) {
                auto& t = find_entry(c["targets"], "name", runner);
                const auto before_root = prefix(t);
                const auto after_root = "tests/" + renamed + "/";
                t["root"] = "tests/" + renamed;
                const auto expected_old_ns = c.at("namespace").get<std::string>() + "::tests::" + identifier(name);
                if (t.at("namespace") == expected_old_ns) {
                    const auto next_ns = c.at("namespace").get<std::string>() + "::tests::" + identifier(renamed);
                    const auto next_inc = derive_include_prefix(next_ns);
                    t["namespace"] = next_ns;
                    t["includePrefix"] = next_inc;
                    t["exportMacro"] = derive_export_macro(next_inc);
                }
                const auto old_stem = test_entry_stem(name);
                const auto new_stem = test_entry_stem(renamed);
                for (const auto& f : old.at("files")) {
                    if (f.at("target") != runner) continue;
                    const auto path = f.at("path").get<std::string>();
                    std::string tail = path.starts_with(before_root)
                        ? path.substr(before_root.size())
                        : "src/" + fs::path(path).filename().generic_string();
                    if (f.at("kit").get<std::string>().empty() &&
                        !is_class_owned_file(old, path) &&
                        tail.starts_with("src/")) {
                        tail = "src/" + rename_entry_leaf(tail.substr(4), old_stem, new_stem);
                    }
                    ctx.move(path, after_root + tail);
                }
                ctx.rename_target(runner, renamed);
                runner = renamed;
            }
        }
        const auto enabled = choose(opts, "enabled", "Enable test",
                                    test.at("enabled") == true ? "true" : "false", ctx.edit_yes("enabled"), {"true", "false"});
        require(enabled == "true" || enabled == "false", "Enabled must be true or false");
        test["enabled"] = enabled == "true";
        static const std::regex timeout_re("[0-9]{1,5}");
        const auto timeout = choose(opts, "timeout", "Timeout in seconds",
                                    std::to_string(test.at("timeout").get<int>()), ctx.edit_yes("timeout"), {},
                                    [](const std::string& value) {
                                        require(std::regex_match(value, timeout_re) &&
                                                    std::stoi(value) >= 1 && std::stoi(value) <= 86400,
                                                "Test timeout must be 1..86400 seconds");
                                    });
        test["timeout"] = std::stoi(timeout);
        const auto arguments = choose(opts, "args", "Arguments (JSON string array)",
                                      test.at("arguments").dump(), ctx.edit_yes("args"), {}, [](const std::string& value) {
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
}

} // namespace cmint::structure_detail
