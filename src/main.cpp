#include "cli_internal.hpp"

#include <iostream>
#include <memory>
#include <utility>

namespace {
using namespace cmint;
using namespace cmint::cli_detail;

int dispatch(int argc, char** argv) {
    {
        std::string full_summary = "cmint";
        for (int i = 1; i < argc; ++i) {
            full_summary += ' ';
            full_summary += argv[i];
        }
        std::string cmd_label = (argc > 1 && argv[1][0] != '-') ? std::string(argv[1]) : std::string("cmint");
        detail::set_history_invocation(std::move(cmd_label), std::move(full_summary));
    }
    // Split pass-through arguments after '--' for `cmint run ... -- <args...>`.
    std::vector<char*> cli_argv;
    std::vector<std::string> run_passthrough_args;
    bool split_passthrough = (argc > 1 && std::string(argv[1]) == "run");
    bool after_dashdash = false;
    for (int i = 0; i < argc; ++i) {
        if (split_passthrough && !after_dashdash && std::string(argv[i]) == "--") {
            after_dashdash = true;
            continue;
        }
        if (after_dashdash) run_passthrough_args.emplace_back(argv[i]);
        else cli_argv.push_back(argv[i]);
    }
    const int parsed_argc = static_cast<int>(cli_argv.size());
    char** parsed_argv = cli_argv.data();

    int exit_code = 0;
    NewOptions create;
    LocalOptions local;
    DependencyOptions deps_list, deps_add, deps_edit, deps_remove;
    std::string project_directory{"."}, set_directory{"."};
    std::vector<std::string> set_args;
    std::vector<std::string> help_topic;
    bool edit_dry_run{}, set_dry_run{}, baseline_dry_run{};

    CLI::App app{"cmint " CMINT_VERSION " | Modern C++ project scaffolding", "cmint"};
    app.require_subcommand(0, 1);
    app.option_defaults()->disable_flag_override();
    app.set_help_flag("-h,--help", "Show help and exit");
    app.set_version_flag("--version", "cmint " CMINT_VERSION, "Show version and exit");
    auto formatter = std::make_shared<HelpFormatter>();
    formatter->column_width(29);
    formatter->right_column_width(50);
    formatter->long_option_alignment_ratio(0.17f);
    formatter->label("POSITIONALS", "Arguments");
    formatter->label("OPTIONS", "options");
    formatter->label("REQUIRED", "(required)");
    formatter->label("SUBCOMMAND", "command");
    formatter->enable_description_formatting(false);
    formatter->enable_footer_formatting(false);
    app.formatter(formatter);
    app.failure_message([](const CLI::App* command, const CLI::Error& error) {
        std::string invocation = command->get_name();
        while (!command->get_subcommands().empty()) {
            command = command->get_subcommands().front();
            invocation += " " + command->get_name();
        }
        return std::string(terminal::color(terminal::error, true)) + "Error:" +
            terminal::color(terminal::reset, true) + " " + error.what() +
            "\nRun '" + invocation + " --help' for usage.\n";
    });

    const auto command = [&](const char* name, const char* description, const char* group) {
        return app.add_subcommand(name, description)->group(group);
    };
    const auto directory = [](CLI::App& cmd, auto& target) {
        return cmd.add_option("directory", target, "Project directory (default: current directory)")
            ->type_name("PATH");
    };
    const auto dry_run = [](CLI::App& cmd, bool& target) {
        cmd.add_flag("--dry-run", target, "Preview changes without writing files");
    };

    auto& new_cmd = *command("new", "Create a project with a guided wizard", "Project commands");
    auto* destination = new_cmd.add_option("directory", create.directory, "New or empty destination directory")
        ->type_name("PATH");
    new_cmd.add_flag("--yes", create.yes, "Use defaults and skip prompts")->needs(destination);
    new_cmd.add_option("--name", create.name, "Project name")->type_name("NAME")->check(option_value);
    new_cmd.add_option("--namespace", create.name_space, "Public C++ namespace")
        ->type_name("NAME")->check(option_value);
    new_cmd.add_option("--layout", create.layout, "Workspace (libraries/core + apps/), single library, or single app")
        ->check(CLI::IsMember({"app", "workspace", "library"}))->type_name("LAYOUT");
    new_cmd.add_option("--apps", create.apps, "Comma-separated executable names")
        ->type_name("NAMES")->check(option_value);
    new_cmd.add_option("--standard", create.standard, "C++ standard (default: 23)")
        ->check(CLI::IsMember({"17", "20", "23"}))->type_name("YEAR");
    new_cmd.add_option("--library-type", create.library_type, "Core library linkage")
        ->check(CLI::IsMember({"STATIC", "SHARED"}))->type_name("TYPE");
    new_cmd.add_flag("--tests", create.tests, "Include a CTest smoke test");
    new_cmd.add_option("--header-extension", create.header_extension, "Header suffix: h, hh, hpp, hxx (default: hxx)");
    new_cmd.add_option("--source-extension", create.source_extension, "Implementation suffix: cc, cpp, cxx (default: cxx)");
    new_cmd.add_option("--header-guard", create.header_guard, "Header guard style: guard, pragma (default: guard)")
        ->type_name("STYLE");
    new_cmd.add_flag("--vcpkg", create.vcpkg, "Enable vcpkg manifest support");
    new_cmd.add_flag("--no-local", create.no_local, "Skip local toolchain discovery");
    new_cmd.add_flag("--no-agents", create.no_agents, "Skip generating AGENTS.md");
    new_cmd.add_flag("--git", create.git, "Initialize a Git repository");
    dry_run(new_cmd, create.dry_run);
    new_cmd.add_flag("--json", create.json, "Print structured JSON summary (for scripts/agents)");
    new_cmd.footer("Examples:\n  cmint new ./hello\n  cmint new ./hello --yes --layout app --tests");
    new_cmd.callback([&] {
        run_json_write("new", create.dry_run, create.json, [&] { create_project(create); });
    });

    auto& edit = *command("edit", "Change project settings in the wizard", "Project commands");
    auto* edit_dir_opt = directory(edit, project_directory);
    dry_run(edit, edit_dry_run);
    edit.callback([&] {
        if (!edit.get_subcommands().empty()) return;
        detail::ScopedHistoryContext hist_ctx("edit", detail::current_history_invocation().second);
        const auto root = resolve_project_root(project_directory);
        auto config = wizard(load_project(root), true);
        reconcile_structure(config);
        if (!confirm("Apply these settings (source files stay untouched)", true))
            throw std::runtime_error("Cancelled; project unchanged");
        save_project(root, config, load_local(root), false, edit_dry_run);
    });

    std::vector<std::shared_ptr<StructureOptions>> structure_options;
    const auto add_structure_commands = [&](CLI::App& parent, const std::string& action) {
        for (const auto* entity : {"target", "kit", "class", "file", "test"}) {
            auto options = std::make_shared<StructureOptions>();
            structure_options.push_back(options);
            auto* cmd = parent.add_subcommand(entity, "Manage project " + std::string(entity));
            if (action == "add" || action == "remove") {
                cmd->add_option("entity-name", options->names,
                    "One or more names (space- or comma-separated); omit for interactive selection/input");
            } else if (action != "list") {
                cmd->add_option("entity-name", options->name,
                    "Name or partial name; omit for interactive selection/input");
            }
            cmd->add_option("-C,--directory", options->directory, "Project directory (default: current)");
            if (action == "list") {
                cmd->add_option("--filter", options->filter, "Case-insensitive name/path search");
                cmd->add_option("--target", options->target, "Filter by owning target");
                if (std::string(entity) == "file" || std::string(entity) == "class")
                    cmd->add_option("--kit", options->kit, "Filter by kit; '-' for none");
                cmd->add_option("--page", options->page, "Page number (default: 1)")->check(CLI::PositiveNumber);
                cmd->add_option("--page-size", options->page_size, "Rows per page (default: 20; max: 100)")
                    ->check(CLI::Range(1, 100));
                cmd->add_flag("--all", options->all, "Show all matching rows");
                cmd->add_flag("--json", options->json, "Print all matching records as JSON (for scripts)");
            }
            if (action != "list") {
                cmd->add_flag("--yes", options->yes, "Skip prompts; confirm deletion when removing");
                cmd->add_flag("--dry-run", options->dry_run, "Preview the complete file transaction");
                if (action == "remove")
                    cmd->add_flag("--force", options->force,
                                  "Force removal: auto-unlink dependent targets/kits, remove dependent tests, and bypass #include checks");
                cmd->add_flag("--json", options->json, "Print structured JSON summary (for scripts/agents)");
            }
            if (action == "add" || action == "edit") {
                const std::string kind(entity);
                if (action == "edit")
                    cmd->add_option("--name", options->renamed,
                                    "New name or path (pass --namespace to also rename target/kit namespace with --yes)");
                if (kind == "target") {
                    cmd->add_option("--type", options->type, "STATIC, SHARED, INTERFACE (header-only) or EXECUTABLE")
                        ->check(CLI::IsMember({"STATIC", "SHARED", "INTERFACE", "EXECUTABLE"}));
                    cmd->add_option("--links", options->links, "Comma-separated project/third-party library targets; '-' clears");
                    if (action == "edit") {
                        cmd->add_option("--add-link", options->add_link,
                                        "Add library link(s) without replacing others (e.g. my_lib,fmt::fmt)");
                        cmd->add_option("--remove-link", options->remove_link,
                                        "Remove library link(s) by target name (e.g. core)");
                    }
                    cmd->add_option("--include-prefix", options->include_prefix,
                                    "Public include prefix under include/ (default: derived from --namespace, e.g. app/net)");
                    cmd->add_option("--export-macro", options->export_macro,
                                    "Symbol export macro name for libraries (default: derived from include prefix, e.g. APP_NET_EXPORT)");
                    cmd->add_option("--defines", options->defines,
                                    "Replace all compile macros (supports win:/macos:/linux:/unix:, debug:/release:, PUBLIC:/PRIVATE:, \"str\"); '-' clears");
                    if (action == "edit") {
                        cmd->add_option("--add-define", options->add_define,
                                        "Add or update compile macro(s) without replacing others (e.g. win:NOMINMAX,debug:LOG=1,PUBLIC:API=2)");
                        cmd->add_option("--remove-define", options->remove_define,
                                        "Remove compile macro(s) by name or condition+name (e.g. FOO or debug:LOG)");
                        cmd->add_option("--define-scope", options->define_scope,
                                        "Change visibility of existing macro(s) without changing value (e.g. FOO=PUBLIC,debug:LOG=PRIVATE)");
                    }
                    cmd->add_option("--system-libs", options->system_libs,
                                    "Comma-separated system libs (supports win:, macos:, linux:, unix:, framework:); '-' clears");
                    cmd->add_option("--warnings-as-errors", options->warnings_as_errors, "Treat warnings as errors (true/false)")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--pch", options->pch,
                                    "Comma-separated precompiled headers (e.g. <vector>,<string>,src/pch.hxx); '-' clears");
                    cmd->add_option("--unity-build", options->unity_build, "Enable CMake Unity Build (true/false)")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--gui", options->gui, "Windows GUI subsystem / hide console window (true/false; EXECUTABLE only)")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--exceptions", options->exceptions, "Enable or disable C++ exceptions (true/false)")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--rtti", options->rtti, "Enable or disable C++ RTTI (true/false)")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--compile-options", options->compile_options,
                                    "Comma-separated compiler flags (supports win:/macos:/linux:/unix:/msvc:/gcc:/clang:); '-' clears");
                    cmd->add_option("--link-options", options->link_options,
                                    "Comma-separated linker flags (supports win:/macos:/linux:/unix:/msvc:/gcc:/clang:); '-' clears");
                    cmd->add_option("--assets", options->assets,
                                    "Replace runtime assets to copy/install (e.g. assets,configs/app.json:configs/app.json); '-' clears");
                    if (action == "edit") {
                        cmd->add_option("--add-asset", options->add_asset,
                                        "Add or update runtime asset(s) without replacing others");
                        cmd->add_option("--remove-asset", options->remove_asset,
                                        "Remove runtime asset(s) by source path");
                    }
                    cmd->add_option("--scope", options->scope, "Visibility for selected links/defines")
                        ->check(CLI::IsMember({"PUBLIC", "PRIVATE"}));
                }
                if (kind == "test") {
                    if (action == "add") {
                        cmd->add_option("--type", options->type, "unit (independent C++) or command (run executable)")
                            ->check(CLI::IsMember({"unit", "command"}));
                        cmd->add_option("--framework", options->framework,
                                        "Unit test template: plain (default), catch2, or gtest")
                            ->check(CLI::IsMember({"plain", "catch2", "gtest"}));
                    }
                    cmd->add_option("--target", options->target, "Target under test");
                    cmd->add_option("--links", options->links, "Unit runner library links (include the tested library)");
                    cmd->add_option("--enabled", options->enabled, "Enable or disable this test")
                        ->check(CLI::IsMember({"true", "false"}));
                    cmd->add_option("--timeout", options->timeout, "Timeout in seconds (1..86400)");
                    cmd->add_option("--args", options->arguments, "Test arguments as a JSON string array; [] clears");
                }
                if (kind == "kit") cmd->add_option("--depends", options->depends, "Comma-separated kit dependencies; '-' clears");
                if (kind == "target" || kind == "kit")
                    cmd->add_option("--namespace", options->name_space, "C++ namespace (for example app::net)");
                if (kind == "class" || kind == "kit" || kind == "file") {
                    if (action == "add") cmd->add_option("--target", options->target, "Owning project target");
                    if (action == "add" || kind == "kit") cmd->add_option("--visibility", options->visibility, "public or internal")
                        ->check(CLI::IsMember({"public", "internal"}));
                }
                if ((kind == "class" || kind == "file") && action == "add")
                    cmd->add_option("--kit", options->kit, "Kit name, or '-' for none");
                if (kind == "class") {
                    cmd->add_flag("--template,!--no-template", options->templated,
                                  action == "add" ? "Generate a header-only template class"
                                                  : "Convert class between template and non-template");
                    cmd->add_flag("--split-template,!--no-split-template", options->split_template,
                                  "Split template implementation into a companion .tpp file");
                    cmd->add_option("--template-params", options->template_params,
                                    "Template parameter list inside template <...> (default: typename T)");
                }
                if (kind == "kit") {
                    cmd->add_flag("--template,!--no-template", options->templated,
                                  action == "add"
                                      ? "Header-only kit for templates; classes added to it default to templates"
                                      : "Mark or unmark this kit as a template kit");
                }
            }
            cmd->callback([options, cmd, action, entity, edit_dir_opt, &project_directory, &edit_dry_run] {
                const bool effective_dry_run = options->dry_run || (action == "edit" && edit_dry_run);
                std::string effective_dir = options->directory;
                if (action == "edit" && edit_dir_opt && edit_dir_opt->count() > 0) {
                    if (cmd->count("--directory") > 0) {
                        throw CmintError(ErrorCode::ValidationError,
                                         "Specify project directory only once (use '-C <path>')");
                    }
                    effective_dir = project_directory;
                }
                Json values = Json::object();
                for (const auto& pair : std::vector<std::pair<std::string, std::string>>{
                    {"name", options->renamed}, {"target", options->target}, {"kit", options->kit},
                    {"visibility", options->visibility}, {"type", options->type}, {"links", options->links},
                    {"addLink", options->add_link}, {"removeLink", options->remove_link},
                    {"includePrefix", options->include_prefix}, {"exportMacro", options->export_macro},
                    {"defines", options->defines}, {"addDefine", options->add_define},
                    {"removeDefine", options->remove_define}, {"defineScope", options->define_scope},
                    {"systemLibs", options->system_libs}, {"warningsAsErrors", options->warnings_as_errors},
                    {"pch", options->pch}, {"unityBuild", options->unity_build}, {"gui", options->gui},
                    {"exceptions", options->exceptions}, {"rtti", options->rtti},
                    {"compileOptions", options->compile_options}, {"linkOptions", options->link_options},
                    {"assets", options->assets}, {"addAsset", options->add_asset}, {"removeAsset", options->remove_asset},
                    {"framework", options->framework},
                    {"templateParams", options->template_params},
                    {"namespace", options->name_space}, {"depends", options->depends}, {"scope", options->scope},
                    {"enabled", options->enabled}, {"timeout", options->timeout}, {"args", options->arguments}})
                    if (!pair.second.empty()) values[pair.first] = pair.second;
                if (cmd->get_option_no_throw("--template") && cmd->count("--template"))
                    values["template"] = options->templated;
                if (cmd->get_option_no_throw("--split-template") && cmd->count("--split-template"))
                    values["splitTemplate"] = options->split_template;
                if (action == "remove" && options->force)
                    values["force"] = true;
                if (action == "list") {
                    values["filter"] = options->filter;
                    values["page"] = options->page;
                    values["pageSize"] = options->page_size;
                    values["all"] = options->all;
                    values["json"] = options->json;
                }
                if (action == "list") {
                    structure_command(effective_dir, action, entity, options->name,
                        values, options->yes, effective_dry_run);
                } else if (action == "add" || action == "remove") {
                    run_json_write(action + " " + entity, effective_dry_run, options->json, [&] {
                        structure_command(effective_dir, action, entity, options->names,
                            values, options->yes, effective_dry_run);
                    });
                } else {
                    run_json_write(action + " " + entity, effective_dry_run, options->json, [&] {
                        structure_command(effective_dir, action, entity, options->name,
                            values, options->yes, effective_dry_run);
                    });
                }
            });
        }
    };
    auto& add_structure = *command("add", "Add targets, kits, classes, files and tests", "Structure commands");
    add_structure.require_subcommand(1);
    add_structure_commands(add_structure, "add");
    add_structure_commands(edit, "edit");
    auto& remove_structure = *command("remove", "Remove structure and its registered business files", "Structure commands");
    remove_structure.require_subcommand(1);
    add_structure_commands(remove_structure, "remove");
    auto& list_structure = *command("list", "List targets, kits, classes, files and tests", "Structure commands");
    list_structure.require_subcommand(1);
    add_structure_commands(list_structure, "list");

    auto& show = *command("show", "Print shared settings as JSON", "Project commands");
    directory(show, project_directory);
    show.callback([&] { std::cout << json_text(load_project(resolve_project_root(project_directory))); });

    bool tree_files{}, tree_json{}, tree_yes{};
    std::string tree_target, tree_kit, tree_file, tree_output, tree_directory{"."};
    int tree_max_lines{40};
    auto& tree = *command("tree", "Show the UML architecture and dependency diagram", "Structure commands");
    directory(tree, tree_directory);
    tree.add_option("-C", tree_directory, "Project directory (default: current or parent)")->type_name("PATH");
    tree.add_option("--target", tree_target, "Focus diagram on one target and its dependency closure")->type_name("TARGET");
    tree.add_option("--kit", tree_kit, "Focus diagram on one kit and its dependency closure")->type_name("KIT");
    tree.add_option("--file", tree_file, "Focus diagram on one file, its direct #includes, and owning target")->type_name("FILE");
    tree.add_option("-o,--output", tree_output, "Dump diagram directly to a text file")->type_name("PATH");
    tree.add_option("--max-lines", tree_max_lines, "Line threshold before prompting to display or dump (default: 40)")
        ->check(CLI::PositiveNumber);
    tree.add_flag("--files", tree_files, "Include registered source files");
    tree.add_flag("--yes", tree_yes, "Print full diagram without prompting on long output");
    tree.add_flag("--json", tree_json, "Output the relationship database as JSON");
    tree.footer("Examples:\n  cmint tree\n  cmint tree --target network\n  cmint tree --kit http\n"
                "  cmint tree --file main.cxx\n  cmint tree --target network -o network-depmap.txt");
    tree.callback([&] {
        Json opts = {
            {"files", tree_files}, {"json", tree_json}, {"yes", tree_yes},
            {"target", tree_target}, {"kit", tree_kit}, {"file", tree_file},
            {"output", tree_output}
        };
        if (tree.count("--max-lines")) opts["maxLines"] = tree_max_lines;
        tree_command(tree_directory, opts);
    });

    bool set_json{}, set_migrate{}, set_yes{};
    auto& set = *command("set", "Change one shared project setting", "Project commands");
    set.add_option("-C,--directory", set_directory, "Project directory (default: current or parent)")->type_name("PATH");
    set.add_option("args", set_args, "<key> <value> (or legacy: <directory> <key> <value>)")
        ->expected(2, 3)->required()->type_name("ARGS");
    set.add_flag("--migrate", set_migrate, "With header-guard: convert existing tracked header files to the new style");
    set.add_flag("--yes", set_yes, "Skip interactive confirmation prompts");
    dry_run(set, set_dry_run);
    set.add_flag("--json", set_json, "Print structured JSON summary (for scripts/agents)");
    set.footer("Keys: name, version, standard, apps, library-type, header-guard, tests, vcpkg, baseline\n"
               "Examples:\n  cmint set standard 20\n  cmint set header-guard pragma --migrate\n  cmint set version 1.2.0 -C ./hello");
    set.callback([&] {
        run_json_write("set", set_dry_run, set_json, [&] {
            const std::string target_dir = set_args.size() == 3 ? set_args[0] : set_directory;
            const std::string key = set_args.size() == 3 ? set_args[1] : set_args[0];
            const std::string value = set_args.size() == 3 ? set_args[2] : set_args[1];
            const auto root = resolve_project_root(target_dir);
            auto config = project_config(root);
            const auto old_config = config;
            const auto old_guard = header_guard(config);
            set_value(config, key, value);
            const bool is_guard_key = (key == "header-guard" || key == "headerGuard");
            if (set_migrate && !is_guard_key)
                throw std::runtime_error("--migrate is only supported with 'set header-guard <guard|pragma>'");
            bool do_migrate = set_migrate;
            if (!do_migrate && is_guard_key && !set_yes && !set_json && terminal::is_tty() &&
                header_guard(config) != old_guard) {
                do_migrate = confirm("Migrate existing tracked header files to " +
                                     std::string(header_guard(config) == "pragma" ? "#pragma once" : "include guards"),
                                     false);
            }
            if (do_migrate) {
                auto [changes, expected] = plan_header_guard_migration(root, config);
                save_project(root, config, load_local(root), false, set_dry_run, changes, expected, old_config);
            } else {
                save_project(root, config, load_local(root), false, set_dry_run);
            }
        });
    });

    auto& deps = *command("deps", "List, add, edit, or remove vcpkg dependencies", "Dependency commands");

    auto& list = *deps.add_subcommand("list", "Show installed dependencies and their target/kit graph")
        ->group("Dependency commands");
    list.add_option("-C,--directory", deps_list.directory, "Project directory (default: current)")->type_name("PATH");
    list.add_option("--filter", deps_list.filter, "Case-insensitive search across port, package, target, or kit");
    list.add_option("--target", deps_list.target, "Filter by linked project target");
    list.add_option("--kit", deps_list.kit, "Filter by linked kit");
    list.add_option("--page", deps_list.page, "Page number (default: 1)")->check(CLI::PositiveNumber);
    list.add_option("--page-size", deps_list.page_size, "Entries per page (default: 20; max: 100)")
        ->check(CLI::Range(1, 100));
    list.add_flag("--all", deps_list.all, "Show all matching dependencies");
    list.add_flag("--json", deps_list.json, "Print dependency mappings as JSON (for scripts)");
    list.callback([&] {
        Json opts = {
            {"filter", deps_list.filter}, {"target", deps_list.target}, {"kit", deps_list.kit},
            {"page", deps_list.page}, {"pageSize", deps_list.page_size},
            {"all", deps_list.all}, {"json", deps_list.json}
        };
        deps_command(deps_list.directory, "list", "", opts, false, false);
    });

    auto& add_cmd = *deps.add_subcommand("add", "Add a vcpkg package, link to targets/kits, and install")
        ->group("Dependency commands");
    add_cmd.add_option("port", deps_add.port, "vcpkg port, optionally with features (e.g. fmt or spdlog[fmt]); omit to prompt");
    add_cmd.add_option("-C,--directory", deps_add.directory, "Project directory (default: current)")->type_name("PATH");
    add_cmd.add_option("--target", deps_add.target, "Comma-separated project target(s) receiving the dependency")
        ->type_name("TARGETS")->check(option_value);
    add_cmd.add_option("--kit", deps_add.kit, "Comma-separated kit(s) receiving the dependency")
        ->type_name("KITS")->check(option_value);
    add_cmd.add_option("--scope", deps_add.scope, "Link visibility: PRIVATE or PUBLIC")
        ->check(CLI::IsMember({"PRIVATE", "PUBLIC"}))->type_name("SCOPE");
    add_cmd.add_option("--package", deps_add.package, "CMake package name; '-' means manifest only")
        ->type_name("NAME")->check(option_value);
    add_cmd.add_option("--targets", deps_add.targets, "Comma-separated CMake imported targets")
        ->type_name("TARGETS")->check(option_value);
    add_cmd.add_option("--mode", deps_add.mode, "CMake package lookup (default: CONFIG)")
        ->check(CLI::IsMember({"CONFIG", "MODULE"}))->type_name("MODE");
    add_cmd.add_flag("--no-default-features", deps_add.no_default_features, "Disable port default features");
    add_cmd.add_flag("--no-install", deps_add.no_install, "Update configuration without running CMake/vcpkg build");
    add_cmd.add_flag("--yes", deps_add.yes, "Skip prompts and use defaults");
    dry_run(add_cmd, deps_add.dry_run);
    add_cmd.add_flag("--json", deps_add.json, "Print structured JSON summary (for scripts/agents)");
    add_cmd.footer("Examples:\n  cmint deps add fmt\n  cmint deps add spdlog[fmt] --target core --scope PUBLIC");
    add_cmd.callback([&] {
        Json opts = Json::object();
        if (!deps_add.package.empty()) opts["package"] = deps_add.package;
        if (!deps_add.targets.empty()) opts["targets"] = deps_add.targets;
        if (!deps_add.target.empty()) opts["target"] = deps_add.target;
        if (!deps_add.kit.empty()) opts["kit"] = deps_add.kit;
        if (!deps_add.scope.empty()) opts["scope"] = deps_add.scope;
        if (add_cmd.count("--mode")) opts["mode"] = deps_add.mode;
        opts["noDefaultFeatures"] = deps_add.no_default_features;
        opts["noInstall"] = deps_add.no_install;
        run_json_write("deps add", deps_add.dry_run, deps_add.json, [&] {
            deps_command(deps_add.directory, "add", deps_add.port, opts, deps_add.yes, deps_add.dry_run);
        });
    });

    auto& edit_dep_cmd = *deps.add_subcommand("edit", "Interactively inspect and edit dependency links, visibility, or mapping")
        ->group("Dependency commands");
    edit_dep_cmd.add_option("port", deps_edit.port, "vcpkg port name or partial match; omit to browse dependency graph");
    edit_dep_cmd.add_option("-C,--directory", deps_edit.directory, "Project directory (default: current)")->type_name("PATH");
    edit_dep_cmd.add_option("--add-target", deps_edit.add_target, "Comma-separated project target(s) to link")
        ->type_name("TARGETS")->check(option_value);
    edit_dep_cmd.add_option("--add-kit", deps_edit.add_kit, "Comma-separated kit(s) to link")
        ->type_name("KITS")->check(option_value);
    edit_dep_cmd.add_option("--remove-target", deps_edit.remove_target, "Comma-separated project target(s) to unlink")
        ->type_name("TARGETS")->check(option_value);
    edit_dep_cmd.add_option("--remove-kit", deps_edit.remove_kit, "Comma-separated kit(s) to unlink")
        ->type_name("KITS")->check(option_value);
    edit_dep_cmd.add_option("--target", deps_edit.target, "Project target whose link visibility to update")
        ->type_name("TARGET")->check(option_value);
    edit_dep_cmd.add_option("--scope", deps_edit.scope, "Link visibility: PRIVATE or PUBLIC")
        ->check(CLI::IsMember({"PRIVATE", "PUBLIC"}))->type_name("SCOPE");
    edit_dep_cmd.add_option("--package", deps_edit.package, "Update CMake package name ('-' for manifest only)")
        ->type_name("NAME")->check(option_value);
    edit_dep_cmd.add_option("--targets", deps_edit.targets, "Update comma-separated CMake imported targets")
        ->type_name("TARGETS")->check(option_value);
    edit_dep_cmd.add_option("--mode", deps_edit.mode, "Update CMake package lookup mode")
        ->check(CLI::IsMember({"CONFIG", "MODULE"}))->type_name("MODE");
    edit_dep_cmd.add_option("--features", deps_edit.features, "Update comma-separated vcpkg features ('-' clears)")
        ->type_name("FEATURES")->check(option_value);
    edit_dep_cmd.add_option("--default-features", deps_edit.default_features, "Enable or disable default features")
        ->check(CLI::IsMember({"true", "false"}));
    edit_dep_cmd.add_flag("--no-install", deps_edit.no_install, "Update configuration without running CMake/vcpkg build");
    edit_dep_cmd.add_flag("--yes", deps_edit.yes, "Skip prompts when applying explicit edit flags");
    dry_run(edit_dep_cmd, deps_edit.dry_run);
    edit_dep_cmd.add_flag("--json", deps_edit.json, "Print structured JSON summary (for scripts/agents)");
    edit_dep_cmd.footer("Examples:\n  cmint deps edit\n  cmint deps edit fmt\n  cmint deps edit fmt --target core --scope PUBLIC --yes");
    edit_dep_cmd.callback([&] {
        Json opts = Json::object();
        if (!deps_edit.add_target.empty()) opts["addTarget"] = deps_edit.add_target;
        if (!deps_edit.add_kit.empty()) opts["addKit"] = deps_edit.add_kit;
        if (!deps_edit.remove_target.empty()) opts["removeTarget"] = deps_edit.remove_target;
        if (!deps_edit.remove_kit.empty()) opts["removeKit"] = deps_edit.remove_kit;
        if (!deps_edit.target.empty()) opts["target"] = deps_edit.target;
        if (!deps_edit.scope.empty()) opts["scope"] = deps_edit.scope;
        if (!deps_edit.package.empty()) opts["package"] = deps_edit.package;
        if (!deps_edit.targets.empty()) opts["targets"] = deps_edit.targets;
        if (edit_dep_cmd.count("--mode")) opts["mode"] = deps_edit.mode;
        if (!deps_edit.features.empty()) opts["features"] = deps_edit.features;
        if (!deps_edit.default_features.empty()) opts["defaultFeatures"] = deps_edit.default_features;
        opts["noInstall"] = deps_edit.no_install;
        run_json_write("deps edit", deps_edit.dry_run, deps_edit.json, [&] {
            deps_command(deps_edit.directory, "edit", deps_edit.port, opts, deps_edit.yes, deps_edit.dry_run);
        });
    });

    auto& remove_cmd = *deps.add_subcommand("remove", "Remove one or more ports and unlink from all targets/kits")
        ->group("Dependency commands");
    remove_cmd.add_option("port", deps_remove.ports,
        "One or more vcpkg port names (space- or comma-separated); omit to select interactively");
    remove_cmd.add_option("-C,--directory", deps_remove.directory, "Project directory (default: current)")->type_name("PATH");
    remove_cmd.add_flag("--no-install", deps_remove.no_install, "Update configuration without re-running CMake configure");
    remove_cmd.add_flag("--yes", deps_remove.yes, "Skip confirmation prompt");
    dry_run(remove_cmd, deps_remove.dry_run);
    remove_cmd.add_flag("--json", deps_remove.json, "Print structured JSON summary (for scripts/agents)");
    remove_cmd.callback([&] {
        std::string joined_ports;
        for (const auto& p : deps_remove.ports) {
            if (!joined_ports.empty()) joined_ports += ',';
            joined_ports += p;
        }
        Json opts = {{"noInstall", deps_remove.no_install}};
        run_json_write("deps remove", deps_remove.dry_run, deps_remove.json, [&] {
            deps_command(deps_remove.directory, "remove", joined_ports, opts, deps_remove.yes, deps_remove.dry_run);
        });
    });

    bool baseline_json{};
    auto& baseline = *command("baseline", "Pin the local vcpkg revision", "Dependency commands");
    directory(baseline, project_directory);
    dry_run(baseline, baseline_dry_run);
    baseline.add_flag("--json", baseline_json, "Print structured JSON summary (for scripts/agents)");
    baseline.callback([&] {
        run_json_write("baseline", baseline_dry_run, baseline_json, [&] {
            pin_baseline(resolve_project_root(project_directory), baseline_dry_run);
        });
    });

    VendorOptions vendor_list, vendor_add, vendor_edit, vendor_remove;
    auto& vendor = *command("vendor", "Manage local/prebuilt libraries (DLL/lib/so/dylib, headers, or local CMake)",
                            "Dependency commands");

    auto& vlist = *vendor.add_subcommand("list", "Show vendored libraries and their target/kit links")
        ->group("Dependency commands");
    vlist.add_option("-C,--directory", vendor_list.directory, "Project directory (default: current)")->type_name("PATH");
    vlist.add_option("--filter", vendor_list.filter, "Case-insensitive search across name, type, or CMake target");
    vlist.add_option("--target", vendor_list.target, "Filter by linked project target");
    vlist.add_option("--kit", vendor_list.kit, "Filter by linked kit");
    vlist.add_option("--page", vendor_list.page, "Page number (default: 1)")->check(CLI::PositiveNumber);
    vlist.add_option("--page-size", vendor_list.page_size, "Entries per page (default: 20; max: 100)")
        ->check(CLI::Range(1, 100));
    vlist.add_flag("--all", vendor_list.all, "Show all matching vendors");
    vlist.add_flag("--json", vendor_list.json, "Print vendor mappings as JSON (for scripts)");
    vlist.callback([&] {
        Json opts = {
            {"filter", vendor_list.filter}, {"target", vendor_list.target}, {"kit", vendor_list.kit},
            {"page", vendor_list.page}, {"pageSize", vendor_list.page_size},
            {"all", vendor_list.all}, {"json", vendor_list.json}
        };
        vendor_command(vendor_list.directory, "list", "", opts, false, false);
    });

    auto& vadd = *vendor.add_subcommand("add", "Add a local/prebuilt library (SHARED, STATIC, INTERFACE, CMAKE, or PREFIX)")
        ->group("Dependency commands");
    vadd.add_option("name", vendor_add.name, "Vendor name (lowercase, digits, '-' or '_'); omit to prompt");
    vadd.add_option("-C,--directory", vendor_add.directory, "Project directory (default: current)")->type_name("PATH");
    vadd.add_option("--type", vendor_add.type, "SHARED, STATIC, INTERFACE (header-only), CMAKE (add_subdirectory), or PREFIX (installed Config.cmake SDK)")
        ->check(CLI::IsMember({"SHARED", "STATIC", "INTERFACE", "CMAKE", "PREFIX"}));
    vadd.add_option("--cmake-target", vendor_add.cmake_target, "CMake target name (default: vendor::<name>, <name>::<name> for CMAKE, or <pkg>::core for PREFIX)")
        ->type_name("TARGET")->check(option_value);
    vadd.add_option("--include", vendor_add.include, "Comma-separated include directory path(s)")
        ->type_name("PATHS")->check(option_value);
    vadd.add_option("--lib", vendor_add.lib, "Comma-separated link library path(s) (.lib/.a/.dylib/.so; supports win:/macos:/linux:, debug:/release:)")
        ->type_name("PATHS")->check(option_value);
    vadd.add_option("--dll,--runtime", vendor_add.dll, "Comma-separated runtime dynamic library path(s) (.dll/.dylib/.so) for POST_BUILD copy & install")
        ->type_name("PATHS")->check(option_value);
    vadd.add_option("--source-dir", vendor_add.source_dir, "Local directory containing CMakeLists.txt (for --type CMAKE)")
        ->type_name("PATH")->check(option_value);
    vadd.add_option("--prefix", vendor_add.prefix_dir, "Installed SDK prefix directory containing lib/cmake/<pkg> (for --type PREFIX)")
        ->type_name("PATH")->check(option_value);
    vadd.add_option("--package", vendor_add.package, "CMake package name for find_package (for --type PREFIX)")
        ->type_name("NAME")->check(option_value);
    vadd.add_option("--mode", vendor_add.mode, "CMake find_package mode: CONFIG or MODULE (for --type PREFIX)")
        ->check(CLI::IsMember({"CONFIG", "MODULE"}))->type_name("MODE");
    vadd.add_option("--defines", vendor_add.defines, "Extra INTERFACE compile macros (comma-separated)")
        ->type_name("MACROS")->check(option_value);
    vadd.add_flag("--copy,!--no-copy", vendor_add.copy, "Copy external vendor files into third_party/<name>/");
    vadd.add_option("--target", vendor_add.target, "Comma-separated project target(s) to link")
        ->type_name("TARGETS")->check(option_value);
    vadd.add_option("--kit", vendor_add.kit, "Comma-separated kit(s) to link")
        ->type_name("KITS")->check(option_value);
    vadd.add_option("--scope", vendor_add.scope, "Link visibility: PRIVATE or PUBLIC")
        ->check(CLI::IsMember({"PRIVATE", "PUBLIC"}))->type_name("SCOPE");
    vadd.add_flag("--yes", vendor_add.yes, "Skip prompts and use defaults");
    dry_run(vadd, vendor_add.dry_run);
    vadd.add_flag("--json", vendor_add.json, "Print structured JSON summary (for scripts/agents)");
    vadd.footer("Examples:\n"
                "  cmint vendor add\n"
                "  cmint vendor add foo --type SHARED --include ../foo/include --lib win:../foo/lib/foo.lib --dll win:../foo/bin/foo.dll --copy --yes\n"
                "  cmint vendor add bar --type INTERFACE --include third_party/bar/include --yes\n"
                "  cmint vendor add sub --type CMAKE --source-dir third_party/sub --cmake-target sub::sub --yes\n"
                "  cmint vendor add sdk --type PREFIX --prefix ../dist/math-sdk --package math_kit --cmake-target math_kit::core --yes");
    vadd.callback([&] {
        Json opts = Json::object();
        if (!vendor_add.type.empty()) opts["type"] = vendor_add.type;
        if (!vendor_add.cmake_target.empty()) opts["cmakeTarget"] = vendor_add.cmake_target;
        if (!vendor_add.include.empty()) opts["include"] = vendor_add.include;
        if (!vendor_add.lib.empty()) opts["lib"] = vendor_add.lib;
        if (!vendor_add.dll.empty()) opts["dll"] = vendor_add.dll;
        if (!vendor_add.source_dir.empty()) opts["sourceDir"] = vendor_add.source_dir;
        if (!vendor_add.prefix_dir.empty()) opts["prefixDir"] = vendor_add.prefix_dir;
        if (!vendor_add.package.empty()) opts["package"] = vendor_add.package;
        if (!vendor_add.mode.empty()) opts["mode"] = vendor_add.mode;
        if (!vendor_add.defines.empty()) opts["defines"] = vendor_add.defines;
        if (vadd.count("--copy")) opts["copy"] = vendor_add.copy;
        if (!vendor_add.target.empty()) opts["target"] = vendor_add.target;
        if (!vendor_add.kit.empty()) opts["kit"] = vendor_add.kit;
        if (!vendor_add.scope.empty()) opts["scope"] = vendor_add.scope;
        run_json_write("vendor add", vendor_add.dry_run, vendor_add.json, [&] {
            vendor_command(vendor_add.directory, "add", vendor_add.name, opts, vendor_add.yes, vendor_add.dry_run);
        });
    });

    auto& vedit = *vendor.add_subcommand("edit", "Edit a vendor's paths, CMake target, defines, or target/kit links")
        ->group("Dependency commands");
    vedit.add_option("name", vendor_edit.name, "Vendor name or partial match; omit to select interactively");
    vedit.add_option("-C,--directory", vendor_edit.directory, "Project directory (default: current)")->type_name("PATH");
    vedit.add_option("--cmake-target", vendor_edit.cmake_target, "Update CMake target name")
        ->type_name("TARGET")->check(option_value);
    vedit.add_option("--include", vendor_edit.include, "Replace include directory path(s) ('-' clears)")
        ->type_name("PATHS")->check(option_value);
    vedit.add_option("--lib", vendor_edit.lib, "Replace link library path(s) ('-' clears)")
        ->type_name("PATHS")->check(option_value);
    vedit.add_option("--dll,--runtime", vendor_edit.dll, "Replace runtime dynamic library path(s) ('-' clears)")
        ->type_name("PATHS")->check(option_value);
    vedit.add_option("--source-dir", vendor_edit.source_dir, "Update local CMake source directory")
        ->type_name("PATH")->check(option_value);
    vedit.add_option("--prefix", vendor_edit.prefix_dir, "Update installed SDK prefix directory")
        ->type_name("PATH")->check(option_value);
    vedit.add_option("--package", vendor_edit.package, "Update CMake package name (for PREFIX)")
        ->type_name("NAME")->check(option_value);
    vedit.add_option("--mode", vendor_edit.mode, "Update CMake find_package mode (CONFIG or MODULE)")
        ->check(CLI::IsMember({"CONFIG", "MODULE"}))->type_name("MODE");
    vedit.add_option("--defines", vendor_edit.defines, "Replace INTERFACE compile macros ('-' clears)")
        ->type_name("MACROS")->check(option_value);
    vedit.add_option("--add-target", vendor_edit.add_target, "Comma-separated project target(s) to link")
        ->type_name("TARGETS")->check(option_value);
    vedit.add_option("--add-kit", vendor_edit.add_kit, "Comma-separated kit(s) to link")
        ->type_name("KITS")->check(option_value);
    vedit.add_option("--remove-target", vendor_edit.remove_target, "Comma-separated project target(s) to unlink")
        ->type_name("TARGETS")->check(option_value);
    vedit.add_option("--remove-kit", vendor_edit.remove_kit, "Comma-separated kit(s) to unlink")
        ->type_name("KITS")->check(option_value);
    vedit.add_option("--scope", vendor_edit.scope, "Link visibility: PRIVATE or PUBLIC")
        ->check(CLI::IsMember({"PRIVATE", "PUBLIC"}))->type_name("SCOPE");
    vedit.add_flag("--yes", vendor_edit.yes, "Skip prompts when applying explicit edit flags");
    dry_run(vedit, vendor_edit.dry_run);
    vedit.add_flag("--json", vendor_edit.json, "Print structured JSON summary (for scripts/agents)");
    vedit.callback([&] {
        Json opts = Json::object();
        if (!vendor_edit.cmake_target.empty()) opts["cmakeTarget"] = vendor_edit.cmake_target;
        if (!vendor_edit.include.empty()) opts["include"] = vendor_edit.include;
        if (!vendor_edit.lib.empty()) opts["lib"] = vendor_edit.lib;
        if (!vendor_edit.dll.empty()) opts["dll"] = vendor_edit.dll;
        if (!vendor_edit.source_dir.empty()) opts["sourceDir"] = vendor_edit.source_dir;
        if (!vendor_edit.prefix_dir.empty()) opts["prefixDir"] = vendor_edit.prefix_dir;
        if (!vendor_edit.package.empty()) opts["package"] = vendor_edit.package;
        if (!vendor_edit.mode.empty()) opts["mode"] = vendor_edit.mode;
        if (!vendor_edit.defines.empty()) opts["defines"] = vendor_edit.defines;
        if (!vendor_edit.add_target.empty()) opts["addTarget"] = vendor_edit.add_target;
        if (!vendor_edit.add_kit.empty()) opts["addKit"] = vendor_edit.add_kit;
        if (!vendor_edit.remove_target.empty()) opts["removeTarget"] = vendor_edit.remove_target;
        if (!vendor_edit.remove_kit.empty()) opts["removeKit"] = vendor_edit.remove_kit;
        if (!vendor_edit.scope.empty()) opts["scope"] = vendor_edit.scope;
        run_json_write("vendor edit", vendor_edit.dry_run, vendor_edit.json, [&] {
            vendor_command(vendor_edit.directory, "edit", vendor_edit.name, opts, vendor_edit.yes, vendor_edit.dry_run);
        });
    });

    auto& vremove = *vendor.add_subcommand("remove", "Remove one or more vendors and unlink from all targets/kits")
        ->group("Dependency commands");
    vremove.add_option("name", vendor_remove.names,
        "One or more vendor names (space- or comma-separated); omit to select interactively");
    vremove.add_option("-C,--directory", vendor_remove.directory, "Project directory (default: current)")->type_name("PATH");
    vremove.add_flag("--delete-files,!--keep-files", vendor_remove.delete_files,
                     "Also delete local copied directory third_party/<name>/");
    vremove.add_flag("--yes", vendor_remove.yes, "Skip confirmation prompt");
    dry_run(vremove, vendor_remove.dry_run);
    vremove.add_flag("--json", vendor_remove.json, "Print structured JSON summary (for scripts/agents)");
    vremove.callback([&] {
        std::string joined_names;
        for (const auto& n : vendor_remove.names) {
            if (!joined_names.empty()) joined_names += ',';
            joined_names += n;
        }
        Json opts = Json::object();
        if (vremove.count("--delete-files")) opts["deleteFiles"] = vendor_remove.delete_files;
        run_json_write("vendor remove", vendor_remove.dry_run, vendor_remove.json, [&] {
            vendor_command(vendor_remove.directory, "remove", joined_names, opts, vendor_remove.yes, vendor_remove.dry_run);
        });
    });

    bool doctor_check_update{};
    auto& doctor_cmd = *command("doctor", "Inspect installed tools and compilers", "Toolchain and build");
    doctor_cmd.add_flag("--check-update", doctor_check_update, "Check GitHub Releases for a newer version of cmint");
    doctor_cmd.callback([&] { doctor(doctor_check_update); });

    std::string upgrade_version, upgrade_dir;
    bool upgrade_check{}, upgrade_yes{}, upgrade_force{}, upgrade_dry_run{}, upgrade_json{};
    auto& upgrade_cmd = *command("upgrade", "Check for or install a newer cmint release", "Toolchain and build");
    upgrade_cmd.add_option("--version", upgrade_version, "Specific release version (e.g. 1.1.0; default: latest)")
        ->type_name("VER")->check(option_value);
    upgrade_cmd.add_option("--install-dir", upgrade_dir, "Target installation directory")
        ->type_name("PATH")->check(option_value);
    upgrade_cmd.add_flag("--check", upgrade_check, "Only check whether an update is available");
    upgrade_cmd.add_flag("--yes", upgrade_yes, "Skip confirmation prompts");
    upgrade_cmd.add_flag("--force", upgrade_force, "Allow reinstalling the same version or downgrading");
    dry_run(upgrade_cmd, upgrade_dry_run);
    upgrade_cmd.add_flag("--json", upgrade_json, "Print structured JSON summary");
    upgrade_cmd.callback([&] {
        Json extra = Json::object();
        run_json_write("upgrade", upgrade_dry_run, upgrade_json, [&] {
            const auto summary = upgrade_command(
                upgrade_version, upgrade_dir, upgrade_check, upgrade_yes, upgrade_dry_run, upgrade_force);
            extra["currentVersion"] = summary.current_version;
            extra["targetVersion"] = summary.target_version;
            extra["updateAvailable"] = summary.update_available;
        }, &extra);
    });

    std::string ci_dir{"."}, ci_platforms, ci_output;
    bool ci_format_check{}, ci_install_check{}, ci_force{}, ci_yes{}, ci_dry_run{}, ci_json{};
    auto& ci_cmd = *command("ci", "Generate CI workflow configurations", "Project commands");
    auto& ci_init = *ci_cmd.add_subcommand("init", "Generate a GitHub Actions CI workflow for this project")
        ->group("Project commands");
    ci_init.add_option("-C,--directory", ci_dir, "Project directory (default: current)")->type_name("PATH");
    ci_init.add_option("--platforms", ci_platforms, "Comma-separated CI runners: ubuntu, macos, windows (default: all)")
        ->type_name("LIST")->check(option_value);
    ci_init.add_flag("--format-check,!--no-format-check", ci_format_check, "Include clang-format check job");
    ci_init.add_flag("--install-check,!--no-install-check", ci_install_check, "Include cmake --install verification");
    ci_init.add_option("--output", ci_output, "Workflow file path (default: .github/workflows/ci.yml)")
        ->type_name("PATH")->check(option_value);
    ci_init.add_flag("--force", ci_force, "Overwrite existing workflow file");
    ci_init.add_flag("--yes", ci_yes, "Skip interactive prompts and use defaults");
    dry_run(ci_init, ci_dry_run);
    ci_init.add_flag("--json", ci_json, "Print structured JSON summary");
    ci_init.callback([&] {
        Json opts = Json::object();
        if (!ci_platforms.empty()) opts["platforms"] = ci_platforms;
        if (ci_init.count("--format-check")) opts["formatCheck"] = ci_format_check;
        if (ci_init.count("--install-check")) opts["installCheck"] = ci_install_check;
        if (!ci_output.empty()) opts["output"] = ci_output;
        if (ci_force) opts["force"] = true;
        run_json_write("ci init", ci_dry_run, ci_json, [&] {
            ci_init_command(ci_dir, opts, ci_yes, ci_dry_run);
        });
    });

    auto& local_cmd = *command("local", "Set up this machine's toolchain and presets", "Toolchain and build");
    directory(local_cmd, local.directory);
    local_cmd.add_flag("--yes", local.yes, "Skip prompts and keep existing settings where possible");
    local_cmd.add_option("--toolchain", local.toolchain, "Toolchain ID from cmint doctor")
        ->type_name("ID")->check(option_value);
    local_cmd.add_option("--vcpkg-root", local.vcpkg_root, "Path to vcpkg; '-' clears it")
        ->type_name("PATH")->check(option_value);
    local_cmd.add_option("--triplet", local.triplet, "Override the native triplet; '-' clears it")
        ->type_name("NAME")->check(option_value);
    local_cmd.add_option("--build-type", local.build_type, "Local CMake build configuration")
        ->check(CLI::IsMember({"Debug", "Release", "RelWithDebInfo", "MinSizeRel"}))->type_name("TYPE");
    local_cmd.add_option("--sanitizer", local.sanitizer, "Enable a runtime sanitizer (Unix only)")
        ->check(CLI::IsMember({"none", "address", "thread"}))->type_name("KIND");
    local_cmd.add_option("--lto", local.lto, "Enable or disable link-time optimization")
        ->check(CLI::IsMember({"on", "off", "true", "false"}))->type_name("STATE");
    local_cmd.add_option("--launcher", local.launcher, "Compiler cache launcher: auto, ccache, sccache, or off")
        ->check(CLI::IsMember({"auto", "ccache", "sccache", "off", "none", "-"}))->type_name("KIND");
    dry_run(local_cmd, local.dry_run);
    local_cmd.add_flag("--json", local.json, "Print structured JSON summary (for scripts/agents)");
    local_cmd.callback([&] {
        run_json_write("local", local.dry_run, local.json, [&] {
            const auto root = resolve_project_root(local.directory);
            const auto config = load_project(root);
            const auto updated = edit_local(load_local(root), local);
            save_project(root, config, updated, false, local.dry_run);
        });
    });

    std::string cfg_dir{"."};
    bool cfg_fresh{};
    auto& configure_cmd = *command("configure", "Configure and export the compilation database", "Toolchain and build");
    directory(configure_cmd, cfg_dir);
    configure_cmd.add_flag("--fresh", cfg_fresh, "Force a fresh CMake configure clearing cached variables");
    configure_cmd.callback([&] {
        BuildOptions opts;
        opts.fresh = cfg_fresh;
        build_lifecycle(cfg_dir, opts);
    });

    std::string build_dir{"."};
    std::vector<std::string> build_targets;
    bool build_all{}, build_fresh{};
    auto& build_cmd = *command("build", "Analyze affected modules and build incrementally", "Toolchain and build");
    directory(build_cmd, build_dir);
    build_cmd.add_option("-t,--target", build_targets, "Build only specific target(s) (repeatable or comma-separated)")
        ->type_name("TARGETS")->check(option_value);
    build_cmd.add_flag("--all", build_all, "Also build affected unit test runners");
    build_cmd.add_flag("--fresh", build_fresh, "Force a fresh CMake configure and clean rebuild");
    build_cmd.callback([&] {
        BuildOptions opts;
        opts.build = true;
        opts.build_all = build_all;
        opts.fresh = build_fresh;
        for (const auto& raw : build_targets) {
            for (const auto& t : split(raw, ',')) {
                if (!t.empty()) opts.explicit_targets.push_back(t);
            }
        }
        build_lifecycle(build_dir, opts);
    });

    std::string test_dir{"."}, test_name;
    bool test_select{}, test_yes{}, test_fresh{};
    auto& test_cmd = *command("test", "Build affected test targets and run CTest", "Toolchain and build");
    directory(test_cmd, test_dir);
    test_cmd.add_option("--name", test_name, "Run a named test; partial names use the searchable list");
    test_cmd.add_flag("--select", test_select, "Browse and select one test to run");
    test_cmd.add_flag("--yes", test_yes, "Do not prompt; reject ambiguous names");
    test_cmd.add_flag("--fresh", test_fresh, "Force a fresh CMake configure before building and testing");
    test_cmd.callback([&] {
        const auto root = resolve_project_root(test_dir);
        const auto config = load_project(root);
        auto selected = test_name;
        if (test_select || !test_name.empty()) {
            std::vector<std::string> choices;
            for (const auto& entry : config.value("testCases", Json::array()))
                if (entry.at("enabled") == true) choices.push_back(entry.at("name"));
            const auto matches = matching(choices, test_name, true);
            if (!test_name.empty() && matches.size() == 1) selected = matches.front();
            else {
                if (test_yes) throw std::runtime_error("No unique enabled test matches; use list test or --select without --yes");
                selected = pick(choices, "Select a test to run", test_name);
            }
        }
        BuildOptions opts;
        opts.test = true;
        opts.fresh = test_fresh;
        opts.test_name = selected;
        build_lifecycle(root, opts);
    });

    std::string run_target, run_directory{"."};
    bool run_no_build{}, run_yes{};
    auto& run_cmd = *command("run", "Build and run an executable target", "Toolchain and build");
    run_cmd.add_option("target", run_target, "Executable target name (auto-selected if only one)");
    run_cmd.add_option("-C,--directory", run_directory, "Project directory (default: current or parent)")->type_name("PATH");
    run_cmd.add_flag("--no-build", run_no_build, "Run the existing binary without rebuilding");
    run_cmd.add_flag("--yes", run_yes, "Do not prompt when multiple executables exist");
    run_cmd.footer("Examples:\n  cmint run\n  cmint run my_app -- --port 8080");
    run_cmd.callback([&] {
        exit_code = run_project(run_directory, run_target, run_passthrough_args, run_no_build, run_yes);
    });

    std::string status_directory{"."};
    bool status_sync{}, status_yes{}, status_dry_run{}, status_json{};
    auto& status_cmd = *command("status", "Check source drift, missing files, and unlinked dependencies", "Project commands");
    status_cmd.add_option("-C,--directory", status_directory, "Project directory (default: current or parent)")->type_name("PATH");
    status_cmd.add_flag("--sync", status_sync, "Register untracked files and prune missing entries");
    status_cmd.add_flag("--yes", status_yes, "Skip confirmation when syncing");
    dry_run(status_cmd, status_dry_run);
    status_cmd.add_flag("--json", status_json, "Print status report as JSON");
    status_cmd.callback([&] {
        detail::ScopedHistoryContext hist_ctx("status --sync", detail::current_history_invocation().second);
        status_command(status_directory, status_sync, status_yes, status_dry_run, status_json);
    });

    std::string refresh_directory{"."};
    bool refresh_force{}, refresh_yes{}, refresh_dry_run{}, refresh_json{};
    auto& refresh_cmd = *command("refresh", "Upgrade project configs and managed files to the latest cmint defaults", "Project commands");
    auto* refresh_pos = directory(refresh_cmd, refresh_directory);
    auto* refresh_opt = refresh_cmd.add_option("-C", refresh_directory, "Project directory (default: current or parent)")->type_name("PATH");
    refresh_cmd.add_flag("--force", refresh_force,
                         "Overwrite customized or missing tool configs (.clang-tidy, .clang-format, .clangd) with cmint defaults");
    refresh_cmd.add_flag("--yes", refresh_yes, "Skip confirmation prompts when overwriting customized configs");
    dry_run(refresh_cmd, refresh_dry_run);
    refresh_cmd.add_flag("--json", refresh_json, "Print structured JSON summary (for scripts/agents)");
    refresh_cmd.footer("Examples:\n  cmint refresh\n  cmint refresh --dry-run\n  cmint refresh --force --yes");
    refresh_cmd.callback([&] {
        run_json_write("refresh", refresh_dry_run, refresh_json, [&] {
            if (refresh_pos->count() > 0 && refresh_opt->count() > 0)
                throw CmintError(ErrorCode::ValidationError, "Specify project directory only once");
            refresh_project(refresh_directory, refresh_force, refresh_yes, refresh_dry_run);
        });
    });

    std::string undo_directory{"."};
    bool undo_list{}, undo_force{}, undo_yes{}, undo_dry_run{}, undo_json{};
    int undo_steps{1};
    auto& undo_cmd = *command("undo", "Undo recent cmint operations or view audit history", "Project commands");
    auto* undo_pos = directory(undo_cmd, undo_directory);
    auto* undo_opt = undo_cmd.add_option("-C", undo_directory, "Project directory (default: current or parent)")->type_name("PATH");
    undo_cmd.add_flag("--list", undo_list, "Browse recorded operations (interactive FTXUI, or --json for scripts)");
    undo_cmd.add_option("--steps", undo_steps, "Number of operations to undo (1..10, default: 1)")
        ->check(CLI::Range(1, 10));
    undo_cmd.add_flag("--force", undo_force, "Force restore even if affected files have local edits");
    undo_cmd.add_flag("--yes", undo_yes, "Skip confirmation prompts");
    dry_run(undo_cmd, undo_dry_run);
    undo_cmd.add_flag("--json", undo_json, "Print structured JSON output (for scripts/agents)");
    undo_cmd.footer("Examples:\n  cmint undo --list\n  cmint undo\n  cmint undo --force\n  cmint undo --list --json");
    undo_cmd.callback([&] {
        if (undo_pos->count() > 0 && undo_opt->count() > 0)
            throw CmintError(ErrorCode::ValidationError, "Specify project directory only once");
        if (undo_list) {
            undo_command(undo_directory, true, undo_force, undo_yes, undo_dry_run, undo_json, undo_steps);
            return;
        }
        run_json_write("undo", undo_dry_run, undo_json, [&] {
            undo_command(undo_directory, false, undo_force, undo_yes, undo_dry_run, undo_json, undo_steps);
        });
    });

    std::string redo_directory{"."};
    bool redo_list{}, redo_force{}, redo_yes{}, redo_dry_run{}, redo_json{};
    int redo_steps{1};
    auto& redo_cmd = *command("redo", "Redo previously undone cmint operations", "Project commands");
    auto* redo_pos = directory(redo_cmd, redo_directory);
    auto* redo_opt = redo_cmd.add_option("-C", redo_directory, "Project directory (default: current or parent)")->type_name("PATH");
    redo_cmd.add_flag("--list", redo_list, "Browse recorded operations (interactive FTXUI, or --json for scripts)");
    redo_cmd.add_option("--steps", redo_steps, "Number of operations to redo (1..10, default: 1)")
        ->check(CLI::Range(1, 10));
    redo_cmd.add_flag("--force", redo_force, "Force reapply even if affected files have local edits");
    redo_cmd.add_flag("--yes", redo_yes, "Skip confirmation prompts");
    dry_run(redo_cmd, redo_dry_run);
    redo_cmd.add_flag("--json", redo_json, "Print structured JSON output (for scripts/agents)");
    redo_cmd.footer("Examples:\n  cmint redo\n  cmint redo --force\n  cmint redo --list --json");
    redo_cmd.callback([&] {
        if (redo_pos->count() > 0 && redo_opt->count() > 0)
            throw CmintError(ErrorCode::ValidationError, "Specify project directory only once");
        if (redo_list) {
            redo_command(redo_directory, true, redo_force, redo_yes, redo_dry_run, redo_json, redo_steps);
            return;
        }
        run_json_write("redo", redo_dry_run, redo_json, [&] {
            redo_command(redo_directory, false, redo_force, redo_yes, redo_dry_run, redo_json, redo_steps);
        });
    });

    std::string clean_directory{"."};
    bool clean_all{}, clean_dry_run{}, clean_json{};
    auto& clean_cmd = *command("clean", "Remove generated build artifacts", "Toolchain and build");
    clean_cmd.add_option("-C,--directory", clean_directory, "Project directory (default: current or parent)")->type_name("PATH");
    clean_cmd.add_flag("--all", clean_all, "Also remove vcpkg_installed cache");
    dry_run(clean_cmd, clean_dry_run);
    clean_cmd.add_flag("--json", clean_json, "Print structured JSON summary (for scripts/agents)");
    clean_cmd.callback([&] {
        run_json_write("clean", clean_dry_run, clean_json, [&] {
            clean_project(clean_directory, clean_all, clean_dry_run);
        });
    });

    std::string eject_directory{"."};
    bool eject_yes{}, eject_dry_run{}, eject_json{};
    auto& eject_cmd = *command("eject", "Permanently detach from cmint into standalone CMake (irreversible; no undo)", "Project commands");
    eject_cmd.add_option("-C,--directory", eject_directory, "Project directory (default: current or parent)")->type_name("PATH");
    eject_cmd.add_flag("--yes", eject_yes, "Skip confirmation prompt");
    dry_run(eject_cmd, eject_dry_run);
    eject_cmd.add_flag("--json", eject_json, "Print structured JSON summary (for scripts/agents)");
    eject_cmd.footer("Warning: Eject permanently deletes .cmint/ (including undo/redo history) and cannot be undone with 'cmint undo'.\nExamples:\n  cmint eject --dry-run\n  cmint eject --yes");
    eject_cmd.callback([&] {
        run_json_write("eject", eject_dry_run, eject_json, [&] {
            eject_project(eject_directory, eject_yes, eject_dry_run);
        });
    });

    std::string install_directory{"."}, install_prefix;
    bool install_no_build{};
    auto& install_cmd = *command("install", "Build and install project libraries, headers, and executables", "Toolchain and build");
    install_cmd.add_option("-C,--directory", install_directory, "Project directory (default: current or parent)")->type_name("PATH");
    install_cmd.add_option("--prefix", install_prefix, "Install destination directory (default: dist/<project>)")->type_name("PATH");
    install_cmd.add_flag("--no-build", install_no_build, "Install existing build artifacts without rebuilding");
    install_cmd.callback([&] { install_project(install_directory, install_prefix, install_no_build); });

    auto& sync = *command("sync", "Copy the compilation database to the project root", "Toolchain and build");
    directory(sync, project_directory);
    sync.callback([&] {
        const auto root = resolve_project_root(project_directory);
        load_project(root);
        sync_compile_commands(root);
    });

    bool format_check{};
    auto& format = *command("format", "Format registered business sources with clang-format", "Toolchain and build");
    directory(format, project_directory);
    format.add_flag("--check", format_check, "Check formatting without modifying source files");
    format.callback([&] {
        detail::ScopedHistoryContext hist_ctx("format", detail::current_history_invocation().second);
        format_command(project_directory, format_check);
    });

    auto& lint = *command("lint", "Build local targets, then analyze sources with clang-tidy", "Toolchain and build");
    directory(lint, project_directory);
    lint.callback([&] { lint_command(project_directory); });

    std::string completion_shell;
    auto& completion = *command("completion", "Generate shell completion script (bash, zsh, fish, powershell)", "Help");
    completion.add_option("shell", completion_shell, "Target shell: bash, zsh, fish, or powershell")
        ->required()->check(CLI::IsMember({"bash", "zsh", "fish", "powershell"}))->type_name("SHELL");
    completion.footer("Examples:\n"
                      "  eval \"$(cmint completion bash)\"\n"
                      "  eval \"$(cmint completion zsh)\"\n"
                      "  cmint completion fish | source\n"
                      "  cmint completion powershell | Out-String | Invoke-Expression");
    completion.callback([&] { print_completion(app, completion_shell); });

    auto& help = *command("help", "Show help for a command", "Help");
    help.add_option("command", help_topic, "Command path, for example: deps add");
    help.callback([&] { show_help(app, help_topic); });
    app.footer("Quick start:\n  cmint new ./hello\n  cmint build ./hello\n"
               "\nRun 'cmint <command> --help' for options and examples.");

    const bool json_requested = has_json_flag(argc, argv);
    try {
        app.parse(parsed_argc, parsed_argv);
        if (app.get_subcommands().empty()) std::cout << app.help();
        else if (deps.parsed() && deps.get_subcommands().empty()) {
            show_help(app, {"deps"});
        } else if (vendor.parsed() && vendor.get_subcommands().empty()) {
            show_help(app, {"vendor"});
        } else if (ci_cmd.parsed() && ci_cmd.get_subcommands().empty()) {
            show_help(app, {"ci"});
        }
    } catch (const CLI::ParseError& error) {
        if (json_requested && error.get_exit_code() != 0) {
            emit_json_error("INVALID_ARGS", error.what(), "Run 'cmint <command> --help' for usage.");
            return error.get_exit_code();
        }
        return app.exit(error);
    }
    return exit_code;
}
} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    struct ConsoleCodePageGuard {
        UINT out_cp{GetConsoleOutputCP()};
        UINT in_cp{GetConsoleCP()};
        ConsoleCodePageGuard() {
            SetConsoleOutputCP(CP_UTF8);
            SetConsoleCP(CP_UTF8);
            (void)terminal::enable_vt_mode(false);
            (void)terminal::enable_vt_mode(true);
        }
        ~ConsoleCodePageGuard() {
            if (out_cp) SetConsoleOutputCP(out_cp);
            if (in_cp) SetConsoleCP(in_cp);
        }
    } cp_guard;
#endif
    const bool json_requested = has_json_flag(argc, argv);
    try {
        return dispatch(argc, argv);
    } catch (const std::exception& error) {
        if (json_requested) {
            const auto info = classify_error(error);
            emit_json_error(info.code, error.what(), info.hint);
            return 1;
        }
        const auto info = classify_error(error);
        std::cerr << terminal::color(terminal::error, true) << terminal::icon_err() << " Error:"
                  << terminal::color(terminal::reset, true) << ' ' << error.what() << '\n';
        if (!info.hint.empty()) {
            std::cerr << terminal::color(terminal::hint, true) << ' ' << terminal::icon_hint()
                      << " Hint: " << info.hint << terminal::color(terminal::reset, true) << '\n';
        }
        return 1;
    }
}
