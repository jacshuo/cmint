#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <CLI/CLI.hpp>

#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace cmint;

struct NewOptions {
    std::optional<std::string> directory, name, name_space, layout, apps, standard, library_type;
    std::optional<std::string> header_extension, source_extension, header_guard;
    bool yes{}, tests{}, vcpkg{}, no_local{}, no_agents{}, git{}, dry_run{}, json{};
};

struct LocalOptions {
    std::string directory{"."};
    std::optional<std::string> toolchain, vcpkg_root, triplet, build_type, sanitizer, lto, launcher;
    bool yes{}, dry_run{}, json{};
};

struct JsonErrorInfo {
    std::string code;
    std::string hint;
};

bool has_json_flag(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--") break;
        if (arg == "--json") return true;
    }
    return false;
}

std::string error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::ValidationError: return "VALIDATION_ERROR";
        case ErrorCode::NotFound:        return "NOT_FOUND";
        case ErrorCode::Conflict:        return "CONFLICT";
        case ErrorCode::ToolFailed:      return "TOOL_FAILED";
        case ErrorCode::IoError:         return "IO_ERROR";
        case ErrorCode::InternalError:   return "INTERNAL_ERROR";
    }
    return "INTERNAL_ERROR";
}

std::string default_error_hint(ErrorCode code) {
    switch (code) {
        case ErrorCode::ValidationError:
            return "Check command arguments and project settings with 'cmint show'.";
        case ErrorCode::NotFound:
            return "Inspect available items with 'cmint tree --json' or 'cmint list <entity> --json'.";
        case ErrorCode::Conflict:
            return "Use a different name/path, or inspect current state with 'cmint status --json'.";
        case ErrorCode::ToolFailed:
            return "Inspect toolchain setup with 'cmint doctor' or rerun without --json for build logs.";
        case ErrorCode::IoError:
            return "Check file permissions and paths, then retry.";
        case ErrorCode::InternalError:
            return "Rerun without --json for full details.";
    }
    return "Rerun without --json for full details.";
}

JsonErrorInfo classify_error_message(const std::string& message) {
    const auto lower = detail::to_lower_copy(message);
    const auto has = [&](const char* needle) {
        return lower.find(detail::to_lower_copy(needle)) != std::string::npos;
    };
    if (has("not a managed cmint project"))
        return {"NOT_FOUND", "Run inside a cmint project directory or pass -C <path>."};
    if (has("project is locked"))
        return {"CONFLICT", "Wait for any active cmint process to finish, or remove .cmint/lock if stale."};
    if (has("source still includes a file being removed"))
        return {"CONFLICT", "Update the referencing #include directives, or re-run with --force to remove anyway."};
    if (has("still linked by") || has("still has test") || has("still depended on by kit"))
        return {"CONFLICT", "Unlink or remove dependents first, or re-run with --force to clean them up automatically."};
    if (has("already exists") || has("refusing to overwrite") || has("must be new or empty") ||
        has("changed during this operation") || has("collision"))
        return {"CONFLICT", "Use a different name/path, or inspect current state with 'cmint status --json'."};
    if (has("failed with exit code") || has("git init failed") ||
        has("clang-format failed") || has("clang-tidy failed"))
        return {"TOOL_FAILED", "Inspect toolchain setup with 'cmint doctor' or rerun without --json for build logs."};
    if (has("cannot read") || has("cannot write") || has("cannot replace") || has("cannot remove") ||
        has("read failed") || has("write failed") || has("unsafe managed path") || has("symlink/reparse point"))
        return {"IO_ERROR", "Check file permissions and paths, then retry."};
    if (has("run cmint local") || has("another os"))
        return {"VALIDATION_ERROR", "Run 'cmint local --yes --json' to configure this machine."};
    if (has("enable vcpkg") || has("vcpkg root") || has("vcpkg_root"))
        return {"VALIDATION_ERROR", "Configure vcpkg with 'cmint local --yes --vcpkg-root <path>' or enable vcpkg first."};
    if (has("invalid ") || has("must be") || has("fixed after creation") ||
        has("unsupported ") || has("tests are disabled") || has("cancelled") || has("input ended") ||
        has("interactive input"))
        return {"VALIDATION_ERROR", "Check command arguments and project settings with 'cmint show'."};
    if (has("not found") || has("unknown ") || has("no executable") || has("no enabled tests") ||
        has("no unique") || has("missing"))
        return {"NOT_FOUND", "Inspect available items with 'cmint tree --json' or 'cmint list <entity> --json'."};
    return {"INTERNAL_ERROR", "Rerun without --json for full details."};
}

JsonErrorInfo classify_error(const std::exception& error) {
    if (const auto* typed = dynamic_cast<const CmintError*>(&error)) {
        auto info = classify_error_message(error.what());
        const auto code = error_code_name(typed->code());
        if (!typed->hint().empty()) return {code, typed->hint()};
        if (info.code == code) return info;
        return {code, default_error_hint(typed->code())};
    }
    return classify_error_message(error.what());
}

void emit_json_error(const std::string& code, const std::string& message, const std::string& hint) {
    std::cout << json_text(Json{
        {"ok", false},
        {"error", {{"code", code}, {"message", message}, {"hint", hint}}}
    }) << std::flush;
}

template <typename Fn>
void run_json_write(const std::string& command_name, bool dry_run, bool as_json, Fn&& fn,
                    Json* extra_fields = nullptr) {
    if (!as_json) {
        fn();
        return;
    }
    struct Guard {
        std::ostringstream buffer;
        std::streambuf* previous;
        bool prev_json;
        bool active{true};
        Guard() : previous(std::cout.rdbuf(buffer.rdbuf())), prev_json(is_json_mode()) {
            set_json_mode(true);
            begin_change_tracking();
        }
        ~Guard() {
            if (active) {
                std::cout.rdbuf(previous);
                set_json_mode(prev_json);
                (void)end_change_tracking();
            }
        }
    } guard;
    fn();
    std::cout.rdbuf(guard.previous);
    set_json_mode(guard.prev_json);
    const auto changed = end_change_tracking();
    guard.active = false;
    Json payload{
        {"ok", true},
        {"command", command_name},
        {"dryRun", dry_run},
        {"changedFiles", changed}
    };
    if (extra_fields && extra_fields->is_object()) {
        for (const auto& [k, v] : extra_fields->items()) payload[k] = v;
    }
    std::cout << json_text(payload) << std::flush;
}

struct DependencyOptions {
    std::string directory{"."}, port, package, targets, target, kit, scope, mode{"CONFIG"};
    std::vector<std::string> ports;
    std::string add_target, add_kit, remove_target, remove_kit, features, default_features;
    std::string filter;
    int page{1}, page_size{20};
    bool no_default_features{}, no_install{}, yes{}, dry_run{}, json{}, all{};
};

struct VendorOptions {
    std::string directory{"."}, name, type, cmake_target, include, lib, dll, source_dir, prefix_dir, package, mode, defines;
    std::vector<std::string> names;
    std::string target, kit, scope, add_target, add_kit, remove_target, remove_kit;
    std::string filter;
    int page{1}, page_size{20};
    bool copy{}, delete_files{}, yes{}, dry_run{}, json{}, all{};
};

struct StructureOptions {
    std::string directory{"."}, name, renamed, target, kit, visibility, type, links, add_link, remove_link;
    std::string name_space, include_prefix, export_macro, depends, scope;
    std::vector<std::string> names;
    std::string defines, add_define, remove_define, define_scope, system_libs, warnings_as_errors;
    std::string pch, unity_build, gui, exceptions, rtti, compile_options, link_options;
    std::string assets, add_asset, remove_asset, framework;
    std::string template_params;
    std::string filter, enabled, timeout, arguments;
    int page{1}, page_size{20};
    bool yes{}, dry_run{}, force{}, templated{}, split_template{}, json{}, all{};
};

class HelpFormatter final : public CLI::Formatter {
    std::string highlight_name(std::string row) const {
        const auto start = row.find_first_not_of(' ');
        if (start == std::string::npos) return row;
        const auto end = std::min({row.find("  ", start), row.find('\n', start), row.size()});
        row.insert(end, terminal::color(terminal::reset));
        row.insert(start, terminal::color(terminal::accent));
        return row;
    }

public:
    std::string make_group(std::string group, bool positional,
                           std::vector<const CLI::Option*> options) const override {
        if (group == "OPTIONS") group = "Options";
        return Formatter::make_group(std::move(group), positional, std::move(options));
    }

    std::string make_usage(const CLI::App* app, std::string name) const override {
        auto usage = Formatter::make_usage(app, std::move(name));
        if (usage.starts_with('\n')) usage.replace(0, 1, "Usage: ");
        if (usage.ends_with("\n\n")) usage.pop_back();
        return usage;
    }

    std::string make_option_usage(const CLI::Option* option) const override {
        auto name = make_option_name(option, true);
        if (option->get_expected_max() > 1) name += "...";
        return option->get_required() ? "<" + name + ">" : "[" + name + "]";
    }

    std::string make_option(const CLI::Option* option, bool positional) const override {
        return highlight_name(Formatter::make_option(option, positional));
    }

    std::string make_subcommand(const CLI::App* command) const override {
        return highlight_name(Formatter::make_subcommand(command));
    }

    std::string make_help(const CLI::App* app, std::string name, CLI::AppFormatMode mode) const override {
        const auto text = Formatter::make_help(app, std::move(name), mode);
        std::string result;
        std::size_t start = 0;
        while (start < text.size()) {
            const auto end = text.find('\n', start);
            const auto line = std::string_view(text).substr(start, end - start);
            const auto heading_size = line.starts_with("Usage:") ? 6 :
                (!line.empty() && line.front() != ' ' && line.back() == ':' ? line.size() : 0);
            if (heading_size) {
                result += terminal::color(terminal::heading);
                result += line.substr(0, heading_size);
                result += terminal::color(terminal::reset);
            }
            result += line.substr(heading_size);
            if (end == std::string::npos) break;
            result += '\n';
            start = end + 1;
        }
        return result;
    }
};

std::string option_value(const std::string& value) {
    return value.starts_with("--") || value == "-h" ? "Missing value before " + value : "";
}

bool boolean(const std::string& value) {
    if (value == "true" || value == "on") return true;
    if (value == "false" || value == "off") return false;
    throw std::runtime_error("Expected true/false or on/off");
}

void set_value(Json& config, std::string key, const std::string& value) {
    if (key == "library-type") key = "libraryType";
    if (key == "header-guard") key = "headerGuard";
    if (key == "standard") {
        if (value != "17" && value != "20" && value != "23")
            throw std::runtime_error("Standard must be 17, 20 or 23");
        config[key] = std::stoi(value);
    } else if (key == "tests" || key == "vcpkg") {
        config[key] = boolean(value);
    } else if (key == "apps") {
        config[key] = value == "-" ? std::vector<std::string>{} : split(value, ',');
    } else if (key == "name" || key == "version" || key == "libraryType" || key == "baseline" ||
               key == "headerGuard") {
        config[key] = key == "baseline" && value == "-" ? "" : value;
    } else {
        throw std::runtime_error("Unknown/immutable setting: " + key + ". See cmint help.");
    }
    reconcile_structure(config);
    validate_config(config);
}

Json load_local(const fs::path& root) {
    return local_config(root);
}

Json auto_local() {
    const auto tools = discover_toolchains();
    if (tools.empty()) {
        std::cerr << "Warning: no compiler detected; generating shared presets only.\n"
                     "Install a compiler and run cmint local <directory> before building.\n";
        return Json::object();
    }
    std::cout << "Recommended: " << tools.front().version << "\n" << tools.front().compiler << '\n';
    return select_local(tools);
}

Json edit_local(Json old, const LocalOptions& options) {
    const bool interactive = !options.yes && !options.toolchain && !options.vcpkg_root &&
        !options.triplet && !options.build_type && !options.sanitizer && !options.lto && !options.launcher;
    Json local = old;
    if (interactive || options.toolchain || local.empty()) {
        const auto tools = discover_toolchains();
        if (tools.empty()) throw std::runtime_error("No compiler detected; install a compiler and retry local");
        if (interactive || options.toolchain) {
            std::vector<std::string> ids;
            std::map<std::string, std::string> details;
            std::string suggested = tools.front().id;
            for (const auto& tool : tools) {
                ids.push_back(tool.id);
                details[tool.id] = tool.family + " " + tool.architecture + " " + tool.version +
                                   "\n      " + tool.compiler;
            }
            for (const auto& tool : tools)
                if (old.value("compiler", "") == tool.compiler) suggested = tool.id;
            input_value("Local toolchain", suggested, ids,
                [&](const std::string& id) { local = select_local(tools, id); },
                false, options.toolchain, options.yes, details);
        } else local = select_local(tools);
        for (const auto& key : {"vcpkgRoot", "triplet", "buildType", "sanitizer", "lto", "launcher"})
            if (old.contains(key)) local[key] = old.at(key);
    }
    const auto apply = [&](const char* key, const std::optional<std::string>& value) {
        if (value) local[key] = *value == "-" ? "" : *value;
    };
    apply("vcpkgRoot", options.vcpkg_root);
    apply("triplet", options.triplet);
    apply("buildType", options.build_type);
    if (options.lto) local["lto"] = boolean(*options.lto);
    if (options.launcher)
        local["launcher"] = (*options.launcher == "off" || *options.launcher == "none" || *options.launcher == "-")
            ? "" : *options.launcher;
    const auto sanitizer = [&] {
        return input_value("Sanitizer", local.at("sanitizer"),
            host_os() == "Windows" ? std::vector<std::string>{"none"} :
                                    std::vector<std::string>{"none", "address", "thread"},
            [](const std::string& value) {
                if (host_os() == "Windows" && value != "none")
                    throw std::runtime_error("Windows sanitizer presets are intentionally unsupported; choose none");
            }, false, options.sanitizer, options.yes);
    };
    if (options.sanitizer) local["sanitizer"] = sanitizer();
    if (interactive) {
        local["buildType"] = input_value("Build type", local.at("buildType"),
                                         {"Debug", "Release", "RelWithDebInfo", "MinSizeRel"});
        local["sanitizer"] = sanitizer();
        local["lto"] = confirm("Enable checked LTO", local.at("lto"));
        auto root = input_value("vcpkg root (optional; '-' clears)", local.at("vcpkgRoot"), {},
            [](const std::string& value) {
                if (!value.empty() && value != "-" &&
                    !fs::exists(fs::path(value) / "scripts/buildsystems/vcpkg.cmake"))
                    throw std::runtime_error("vcpkg root must contain scripts/buildsystems/vcpkg.cmake");
            });
        local["vcpkgRoot"] = root == "-" ? "" : root;
        std::vector<std::string> triplets{"-"};
        const auto vcpkg = local.at("vcpkgRoot").get<std::string>();
        if (!vcpkg.empty()) {
            for (const auto* folder : {"triplets", "triplets/community"}) {
                const auto directory = fs::path(vcpkg) / folder;
                if (!fs::is_directory(directory)) continue;
                for (const auto& entry : fs::directory_iterator(directory))
                    if (entry.is_regular_file() && entry.path().extension() == ".cmake")
                        triplets.push_back(entry.path().stem().string());
            }
        }
        std::sort(triplets.begin(), triplets.end());
        triplets.erase(std::unique(triplets.begin(), triplets.end()), triplets.end());
        const auto current = local.at("triplet").get<std::string>();
        if (!current.empty() && std::find(triplets.begin(), triplets.end(), current) == triplets.end())
            triplets.push_back(current);
        auto triplet = input_value("vcpkg triplet ('-' = native)", current.empty() ? "-" : current, triplets);
        local["triplet"] = triplet == "-" ? "" : triplet;
    }
    return local;
}

void create_project(const NewOptions& options) {
    auto normalize_dest = [](const std::string& value) {
        auto path = fs::absolute(fs::path(value)).lexically_normal();
        while (path.filename().empty() && path.has_parent_path() && path != path.root_path()) {
            path = path.parent_path();
        }
        return path;
    };
    const auto directory = input_value("Destination directory", "my-project", {},
        [&](const std::string& value) {
            const auto path = normalize_dest(value);
            if (fs::exists(path) && (!fs::is_directory(path) || !fs::is_empty(path)))
                throw CmintError(ErrorCode::Conflict, "Destination must be new or empty: " + path.string());
        }, false, options.directory, options.yes);
    const auto root = normalize_dest(directory);
    auto config = default_config(options.name.value_or(root.filename().string()));
    if (options.name_space) config["namespace"] = *options.name_space;
    if (options.layout) config["layout"] = *options.layout;
    if (options.library_type) config["libraryType"] = *options.library_type;
    if (options.header_extension) config["headerExtension"] = *options.header_extension;
    if (options.source_extension) config["sourceExtension"] = *options.source_extension;
    if (options.header_guard) config["headerGuard"] = *options.header_guard;
    if (config.at("layout") == "library") config["apps"] = Json::array();
    if (options.apps) config["apps"] = split(*options.apps, ',');
    if (options.standard) config["standard"] = std::stoi(*options.standard);
    if (options.tests) config["tests"] = true;
    if (options.vcpkg) config["vcpkg"] = true;
    if (!options.yes) config = wizard(config, false);
    initialize_structure(config);
    validate_config(config);
    const auto local = options.no_local ? Json::object() : auto_local();
    if (options.yes) {
        std::cout << "\nProject configuration:\n" << json_text(config);
    } else {
        std::cout << '\n' << terminal::color(terminal::heading) << "Review project"
                  << terminal::color(terminal::reset)
                  << "\n  Destination   " << root.string()
                  << "\n  Name          " << config.at("name").get<std::string>()
                  << "\n  Namespace     " << config.at("namespace").get<std::string>()
                  << "\n  Version       " << config.at("version").get<std::string>()
                  << "\n  Layout        " << config.at("layout").get<std::string>()
                  << "\n  Standard      C++" << config.at("standard").get<int>()
                  << "\n  Extensions    " << header_extension(config) << " / " << source_extension(config)
                  << "\n  Header guard  " << (header_guard(config) == "pragma" ? "#pragma once" : "include guard")
                  << "\n  Core library  " << (config.at("layout") == "app" ? "none" :
                                                config.at("libraryType").get<std::string>())
                  << "\n  Smoke test    " << (config.at("tests").get<bool>() ? "on" : "off")
                  << "\n  vcpkg         " << (config.at("vcpkg").get<bool>() ? "on" : "off") << '\n';
        for (const auto& app : config.at("apps"))
            std::cout << "  Executable    " << app.get<std::string>() << '\n';
        for (const auto& dep : config.at("dependencies"))
            std::cout << "  vcpkg port    " << dep.at("port").get<std::string>() << '\n';
        if (!confirm(options.dry_run ? "Preview this project" : "Generate this project", true))
            throw std::runtime_error("Cancelled; destination unchanged");
    }
    save_project(root, config, local, true, options.dry_run, {}, {}, Json::object(), options.no_agents);
    if (options.git && !options.dry_run) {
        const auto git = run({"git", "init", "-q"}, root);
        if (git.code != 0) throw std::runtime_error("Project generated, but git init failed:\n" + git.output);
    }
    if (!options.dry_run) {
        std::cout << '\n' << terminal::color(terminal::success) << "Next:"
                  << terminal::color(terminal::reset) << " cmint "
                  << (local.empty() ? "local" : "build") << " \"" << root.string() << "\"\n";
    }
}

Json load_project(const fs::path& root) {
    return project_config(root);
}

void pin_baseline(const fs::path& root, bool dry_run) {
    auto config = load_project(root);
    const auto local = load_local(root);
    if (!config.at("vcpkg").get<bool>()) throw std::runtime_error("Enable vcpkg first");
    auto vcpkg = local.value("vcpkgRoot", "");
    if (vcpkg.empty()) vcpkg = environment("VCPKG_ROOT");
    if (vcpkg.empty() || !fs::exists(fs::path(vcpkg) / "scripts/buildsystems/vcpkg.cmake"))
        throw std::runtime_error("Set a valid VCPKG_ROOT or use cmint local --vcpkg-root");
    const auto result = run({"git", "-C", vcpkg, "rev-parse", "HEAD"});
    if (result.code != 0) throw std::runtime_error(result.output);
    config["baseline"] = trim(result.output);
    save_project(root, config, local, false, dry_run);
}

void show_help(const CLI::App& app, const std::vector<std::string>& topic) {
    const auto* command = &app;
    std::string name = app.get_name();
    for (const auto& part : topic) {
        const auto matches = command->get_subcommands([&](const CLI::App* child) {
            return child->get_name() == part && !child->get_group().empty();
        });
        if (matches.empty()) throw CLI::ValidationError("command", "Unknown help topic: " + name + " " + part);
        command = matches.front();
        name += ' ' + part;
    }
    std::cout << command->get_formatter()->make_help(command, name, CLI::AppFormatMode::Normal);
}

std::vector<const CLI::App*> public_subcommands(const CLI::App& cmd) {
    return cmd.get_subcommands([](const CLI::App* child) { return !child->get_group().empty(); });
}

std::vector<std::string> option_flags(const CLI::App& cmd) {
    std::vector<std::string> flags;
    for (const auto* opt : cmd.get_options()) {
        for (const auto& s : opt->get_snames()) flags.push_back("-" + s);
        for (const auto& l : opt->get_lnames()) flags.push_back("--" + l);
    }
    return flags;
}

std::string join_words(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& w : words) {
        if (!out.empty()) out += ' ';
        out += w;
    }
    return out;
}

std::string escape_single_quotes(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch == '\'') out += "'\\''";
        else if (ch == '\n' || ch == '\r') out += ' ';
        else out += ch;
    }
    return out;
}

void print_completion(const CLI::App& app, const std::string& shell) {
    const auto top_cmds = public_subcommands(app);
    std::vector<std::string> top_names;
    for (const auto* cmd : top_cmds) top_names.push_back(cmd->get_name());
    const auto root_flags = option_flags(app);

    if (shell == "bash") {
        std::cout << "# cmint bash completion (eval \"$(cmint completion bash)\")\n"
                     "_cmint_completions() {\n"
                     "    local cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
                     "    local cmd=\"${COMP_WORDS[1]:-}\"\n"
                     "    local sub=\"${COMP_WORDS[2]:-}\"\n"
                     "    if [[ $COMP_CWORD -eq 1 ]]; then\n"
                     "        COMPREPLY=( $(compgen -W \"" << join_words(top_names) << ' ' << join_words(root_flags) << "\" -- \"$cur\") )\n"
                     "        return 0\n"
                     "    fi\n"
                     "    case \"$cmd\" in\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            const auto flags = option_flags(*cmd);
            std::cout << "        " << cmd->get_name() << ")\n";
            if (!children.empty()) {
                std::vector<std::string> child_names;
                for (const auto* child : children) child_names.push_back(child->get_name());
                std::cout << "            if [[ $COMP_CWORD -eq 2 ]]; then\n"
                             "                COMPREPLY=( $(compgen -W \"" << join_words(child_names) << ' ' << join_words(flags) << "\" -- \"$cur\") )\n"
                             "                return 0\n"
                             "            fi\n"
                             "            case \"$sub\" in\n";
                for (const auto* child : children) {
                    std::cout << "                " << child->get_name() << ") COMPREPLY=( $(compgen -W \""
                              << join_words(option_flags(*child)) << "\" -- \"$cur\") ) ;;\n";
                }
                std::cout << "            esac\n";
            } else if (cmd->get_name() == "completion") {
                std::cout << "            if [[ $COMP_CWORD -eq 2 ]]; then\n"
                             "                COMPREPLY=( $(compgen -W \"bash zsh fish powershell\" -- \"$cur\") )\n"
                             "            else\n"
                             "                COMPREPLY=( $(compgen -W \"" << join_words(flags) << "\" -- \"$cur\") )\n"
                             "            fi\n";
            } else if (cmd->get_name() == "help") {
                std::cout << "            COMPREPLY=( $(compgen -W \"" << join_words(top_names) << "\" -- \"$cur\") )\n";
            } else {
                std::cout << "            COMPREPLY=( $(compgen -W \"" << join_words(flags) << "\" -- \"$cur\") )\n";
            }
            std::cout << "            ;;\n";
        }
        std::cout << "    esac\n"
                     "}\n"
                     "complete -o default -F _cmint_completions cmint\n";
        return;
    }

    if (shell == "zsh") {
        std::cout << "#compdef cmint\n"
                     "# cmint zsh completion (eval \"$(cmint completion zsh)\")\n"
                     "_cmint() {\n"
                     "    local -a commands subcommands opts\n"
                     "    if (( CURRENT == 2 )); then\n"
                     "        commands=(\n";
        for (const auto* cmd : top_cmds) {
            std::cout << "            '" << cmd->get_name() << ':' << escape_single_quotes(cmd->get_description()) << "'\n";
        }
        std::cout << "        )\n"
                     "        _describe -t commands 'cmint command' commands\n"
                     "        return\n"
                     "    fi\n"
                     "    case \"${words[2]}\" in\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            const auto flags = option_flags(*cmd);
            std::cout << "        " << cmd->get_name() << ")\n";
            if (!children.empty()) {
                std::cout << "            if (( CURRENT == 3 )); then\n"
                             "                subcommands=(\n";
                for (const auto* child : children) {
                    std::cout << "                    '" << child->get_name() << ':' << escape_single_quotes(child->get_description()) << "'\n";
                }
                std::cout << "                )\n"
                             "                _describe -t subcommands 'subcommand' subcommands\n";
                if (!flags.empty()) {
                    std::cout << "                if [[ \"${words[3]}\" == -* ]]; then opts=(" << join_words(flags)
                              << "); compadd -- $opts; fi\n";
                }
                std::cout << "                return\n"
                             "            fi\n"
                             "            case \"${words[3]}\" in\n";
                for (const auto* child : children) {
                    std::cout << "                " << child->get_name() << ") opts=(" << join_words(option_flags(*child))
                              << "); compadd -- $opts ;;\n";
                }
                std::cout << "            esac\n";
            } else if (cmd->get_name() == "completion") {
                std::cout << "            if (( CURRENT == 3 )); then compadd -- bash zsh fish powershell; return; fi\n";
            } else if (cmd->get_name() == "help") {
                std::cout << "            compadd -- " << join_words(top_names) << "\n";
            } else {
                std::cout << "            opts=(" << join_words(flags) << "); compadd -- $opts\n";
            }
            std::cout << "            ;;\n";
        }
        std::cout << "    esac\n"
                     "}\n"
                     "if (( $+functions[compdef] )); then compdef _cmint cmint; fi\n";
        return;
    }

    if (shell == "fish") {
        std::cout << "# cmint fish completion (cmint completion fish | source)\n"
                     "complete -c cmint -e\n";
        std::vector<std::string> parent_cmds;
        for (const auto* cmd : top_cmds) {
            if (!public_subcommands(*cmd).empty()) parent_cmds.push_back(cmd->get_name());
        }
        auto emit_fish_opts = [&](const CLI::App& target_cmd, const std::string& cond) {
            for (const auto* opt : target_cmd.get_options()) {
                const auto desc = escape_single_quotes(opt->get_description());
                for (const auto& s : opt->get_snames()) {
                    if (s.size() == 1) {
                        std::cout << "complete -c cmint -n '" << cond << "' -s '" << s
                                  << "' -d '" << desc << "'\n";
                    }
                }
                for (const auto& l : opt->get_lnames()) {
                    std::cout << "complete -c cmint -n '" << cond << "' -l '" << l
                              << "' -d '" << desc << "'\n";
                }
            }
        };
        for (const auto* cmd : top_cmds) {
            std::cout << "complete -c cmint -n '__fish_use_subcommand' -a '" << cmd->get_name()
                      << "' -d '" << escape_single_quotes(cmd->get_description()) << "'\n";
            const auto children = public_subcommands(*cmd);
            if (!children.empty()) {
                std::vector<std::string> exclusions;
                for (const auto* child : children) exclusions.push_back(child->get_name());
                for (const auto& p : parent_cmds) {
                    if (p != cmd->get_name() &&
                        std::find(exclusions.begin(), exclusions.end(), p) == exclusions.end())
                        exclusions.push_back(p);
                }
                const auto no_child = "__fish_seen_subcommand_from " + cmd->get_name() +
                                      "; and not __fish_seen_subcommand_from " + join_words(exclusions);
                emit_fish_opts(*cmd, no_child);
                std::string not_other_parents;
                std::vector<std::string> other_parents;
                for (const auto& p : parent_cmds) {
                    if (p != cmd->get_name()) other_parents.push_back(p);
                }
                if (!other_parents.empty()) {
                    not_other_parents = "; and not __fish_seen_subcommand_from " + join_words(other_parents);
                }
                for (const auto* child : children) {
                    std::cout << "complete -c cmint -n '" << no_child << "' -a '" << child->get_name()
                              << "' -d '" << escape_single_quotes(child->get_description()) << "'\n";
                    const auto child_cond = "__fish_seen_subcommand_from " + cmd->get_name() +
                                            "; and __fish_seen_subcommand_from " + child->get_name() +
                                            (std::find(other_parents.begin(), other_parents.end(), child->get_name()) == other_parents.end()
                                                ? not_other_parents : std::string());
                    emit_fish_opts(*child, child_cond);
                }
            } else if (cmd->get_name() == "completion") {
                std::cout << "complete -c cmint -n '__fish_seen_subcommand_from completion' -a 'bash zsh fish powershell'\n";
                emit_fish_opts(*cmd, "__fish_seen_subcommand_from completion");
            } else {
                emit_fish_opts(*cmd, "__fish_seen_subcommand_from " + cmd->get_name());
            }
        }
        return;
    }

    if (shell == "powershell") {
        std::cout << "# cmint PowerShell completion (cmint completion powershell | Out-String | Invoke-Expression)\n"
                     "Register-ArgumentCompleter -Native -CommandName cmint, cmint.exe -ScriptBlock {\n"
                     "    param($wordToComplete, $commandAst, $cursorPosition)\n"
                     "    $tokens = @($commandAst.CommandElements | ForEach-Object { $_.Extent.Text })\n"
                     "    $rootOpts = @(";
        for (std::size_t i = 0; i < root_flags.size(); ++i) {
            if (i) std::cout << ", ";
            std::cout << "'" << root_flags[i] << "'";
        }
        std::cout << ")\n"
                     "    $top = @(";
        for (std::size_t i = 0; i < top_names.size(); ++i) {
            if (i) std::cout << ", ";
            std::cout << "'" << top_names[i] << "'";
        }
        std::cout << ")\n"
                     "    $subs = @{\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            if (!children.empty()) {
                std::cout << "        '" << cmd->get_name() << "' = @(";
                for (std::size_t i = 0; i < children.size(); ++i) {
                    if (i) std::cout << ", ";
                    std::cout << "'" << children[i]->get_name() << "'";
                }
                std::cout << ")\n";
            }
        }
        std::cout << "        'completion' = @('bash', 'zsh', 'fish', 'powershell')\n"
                     "        'help' = $top\n"
                     "    }\n"
                     "    $opts = @{\n";
        for (const auto* cmd : top_cmds) {
            const auto flags = option_flags(*cmd);
            std::cout << "        '" << cmd->get_name() << "' = @(";
            for (std::size_t i = 0; i < flags.size(); ++i) {
                if (i) std::cout << ", ";
                std::cout << "'" << flags[i] << "'";
            }
            std::cout << ")\n";
            for (const auto* child : public_subcommands(*cmd)) {
                const auto cflags = option_flags(*child);
                std::cout << "        '" << cmd->get_name() << ' ' << child->get_name() << "' = @(";
                for (std::size_t i = 0; i < cflags.size(); ++i) {
                    if (i) std::cout << ", ";
                    std::cout << "'" << cflags[i] << "'";
                }
                std::cout << ")\n";
            }
        }
        std::cout << "    }\n"
                     "    $candidates = @()\n"
                     "    if ($tokens.Count -le 1 -or ($tokens.Count -eq 2 -and $wordToComplete -ne '')) {\n"
                     "        $candidates = $top + $rootOpts\n"
                     "    } else {\n"
                     "        $cmd = $tokens[1]\n"
                     "        if ($tokens.Count -eq 2 -or ($tokens.Count -eq 3 -and $wordToComplete -ne '')) {\n"
                     "            if ($subs.ContainsKey($cmd)) { $candidates += $subs[$cmd] }\n"
                     "            if ($opts.ContainsKey($cmd)) { $candidates += $opts[$cmd] }\n"
                     "        } else {\n"
                     "            $key = \"$cmd $($tokens[2])\"\n"
                     "            if ($opts.ContainsKey($key)) { $candidates = $opts[$key] }\n"
                     "            elseif ($opts.ContainsKey($cmd)) { $candidates = $opts[$cmd] }\n"
                     "        }\n"
                     "    }\n"
                     "    $candidates | Where-Object { $_ -like \"$wordToComplete*\" } | ForEach-Object {\n"
                     "        [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_)\n"
                     "    }\n"
                     "}\n";
        return;
    }

    throw std::runtime_error("Unsupported shell: " + shell + " (expected bash, zsh, fish, or powershell)");
}

int dispatch(int argc, char** argv) {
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
    new_cmd.add_option("--layout", create.layout, "One app, core with apps, or library only")
        ->check(CLI::IsMember({"app", "layered", "library"}))->type_name("LAYOUT");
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
    directory(edit, project_directory);
    dry_run(edit, edit_dry_run);
    edit.callback([&] {
        if (!edit.get_subcommands().empty()) return;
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
                if (action == "edit") cmd->add_option("--name", options->renamed, "New name or path");
                if (kind == "target") {
                    cmd->add_option("--type", options->type, "STATIC, SHARED, INTERFACE (header-only) or EXECUTABLE")
                        ->check(CLI::IsMember({"STATIC", "SHARED", "INTERFACE", "EXECUTABLE"}));
                    cmd->add_option("--links", options->links, "Comma-separated project/third-party library targets; '-' clears");
                    if (action == "edit") {
                        cmd->add_option("--add-link", options->add_link,
                                        "Add library link(s) without replacing others (e.g. my_lib,fmt::fmt)");
                        cmd->add_option("--remove-link", options->remove_link,
                                        "Remove library link(s) by target name (e.g. app_core)");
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
            cmd->callback([options, cmd, action, entity] {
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
                    structure_command(options->directory, action, entity, options->name,
                        values, options->yes, options->dry_run);
                } else if (action == "add" || action == "remove") {
                    run_json_write(action + " " + entity, options->dry_run, options->json, [&] {
                        structure_command(options->directory, action, entity, options->names,
                            values, options->yes, options->dry_run);
                    });
                } else {
                    run_json_write(action + " " + entity, options->dry_run, options->json, [&] {
                        structure_command(options->directory, action, entity, options->name,
                            values, options->yes, options->dry_run);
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
        opts["mode"] = deps_add.mode;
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
    bool upgrade_check{}, upgrade_yes{}, upgrade_dry_run{}, upgrade_json{};
    auto& upgrade_cmd = *command("upgrade", "Check for or install a newer cmint release", "Toolchain and build");
    upgrade_cmd.add_option("--version", upgrade_version, "Specific release version (e.g. 1.1.0; default: latest)")
        ->type_name("VER")->check(option_value);
    upgrade_cmd.add_option("--install-dir", upgrade_dir, "Target installation directory")
        ->type_name("PATH")->check(option_value);
    upgrade_cmd.add_flag("--check", upgrade_check, "Only check whether an update is available");
    upgrade_cmd.add_flag("--yes", upgrade_yes, "Skip confirmation prompts");
    dry_run(upgrade_cmd, upgrade_dry_run);
    upgrade_cmd.add_flag("--json", upgrade_json, "Print structured JSON summary");
    upgrade_cmd.callback([&] {
        Json extra = Json::object();
        run_json_write("upgrade", upgrade_dry_run, upgrade_json, [&] {
            const auto summary = upgrade_command(upgrade_version, upgrade_dir, upgrade_check, upgrade_yes, upgrade_dry_run);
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

    std::string test_name;
    bool test_select{}, test_yes{};
    const auto build_command = [&](const char* name, const char* description, bool build, bool test) {
        auto& cmd = *command(name, description, "Toolchain and build");
        directory(cmd, project_directory);
        if (test) {
            cmd.add_option("--name", test_name, "Run a named test; partial names use the searchable list");
            cmd.add_flag("--select", test_select, "Browse and select one test to run");
            cmd.add_flag("--yes", test_yes, "Do not prompt; reject ambiguous names");
        }
        cmd.callback([&, build, test] {
            const auto root = resolve_project_root(project_directory);
            const auto config = load_project(root);
            auto selected = test_name;
            if (test && (test_select || !test_name.empty())) {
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
            configure_project(root, build, test, selected);
        });
    };
    build_command("configure", "Configure and export the compilation database", false, false);
    build_command("build", "Configure and build the project", true, false);
    build_command("test", "Configure, build, and run CTest", false, true);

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
        status_command(status_directory, status_sync, status_yes, status_dry_run, status_json);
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
    auto& eject_cmd = *command("eject", "Detach from cmint into a standalone CMake project", "Project commands");
    eject_cmd.add_option("-C,--directory", eject_directory, "Project directory (default: current or parent)")->type_name("PATH");
    eject_cmd.add_flag("--yes", eject_yes, "Skip confirmation prompt");
    dry_run(eject_cmd, eject_dry_run);
    eject_cmd.add_flag("--json", eject_json, "Print structured JSON summary (for scripts/agents)");
    eject_cmd.footer("Examples:\n  cmint eject --dry-run\n  cmint eject --yes");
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
        const auto root = resolve_project_root(project_directory);
        const auto config = load_project(root);
        if (config.at("files").empty()) return;
        const auto tool = find_program("clang-format");
        if (tool.empty()) throw CmintError(ErrorCode::ToolFailed, "clang-format not found on PATH; install LLVM first");
        std::vector<std::string> base_args{tool.string(), "--style=file"};
        if (format_check) { base_args.push_back("--dry-run"); base_args.push_back("--Werror"); }
        else base_args.push_back("-i");
        constexpr std::size_t max_batch_chars = 16000;
        std::vector<std::string> batch = base_args;
        std::size_t batch_chars = 0;
        bool failed = false;
        auto flush_batch = [&] {
            if (batch.size() == base_args.size()) return;
            const auto result = run(batch, root);
            std::cout << result.output;
            if (result.code != 0) failed = true;
            batch = base_args;
            batch_chars = 0;
        };
        for (const auto& file : config.at("files")) {
            const auto rel = file.at("path").get<std::string>();
            (void)project_path(root, rel);
            if (batch.size() > base_args.size() && batch_chars + rel.size() + 3 > max_batch_chars) {
                flush_batch();
            }
            batch_chars += rel.size() + 3;
            batch.push_back(rel);
        }
        flush_batch();
        if (failed) throw CmintError(ErrorCode::ToolFailed, "clang-format failed; see diagnostics above");
    });
    auto& lint = *command("lint", "Build local targets, then analyze sources with clang-tidy", "Toolchain and build");
    directory(lint, project_directory);
    lint.callback([&] {
        const auto root = resolve_project_root(project_directory);
        const auto config = load_project(root);
        const auto tool = find_program("clang-tidy");
        if (tool.empty()) throw std::runtime_error("clang-tidy not found on PATH; install LLVM first");
        configure_project(root, true, false);
        bool failed = false;
        for (const auto& file : config.at("files")) {
            if (config.at("tests") == false &&
                std::any_of(config.at("targets").begin(), config.at("targets").end(), [&](const Json& t) {
                    return t.at("name") == file.at("target") && t.value("test", false);
                })) continue;
            const auto path = project_path(root, file.at("path"));
            const auto ext = path.extension();
            if (ext != ".cpp" && ext != ".cc" && ext != ".cxx") continue;
            const auto result = run({tool.string(), "-p", root.string(), path.string()}, root);
            std::cout << result.output;
            if (result.code != 0) failed = true;
        }
        if (failed) throw std::runtime_error("clang-tidy failed; see diagnostics above");
    });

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
}

int main(int argc, char** argv) {
#ifdef _WIN32
    struct ConsoleCodePageGuard {
        UINT out_cp{GetConsoleOutputCP()};
        UINT in_cp{GetConsoleCP()};
        ConsoleCodePageGuard() {
            SetConsoleOutputCP(CP_UTF8);
            SetConsoleCP(CP_UTF8);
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
        std::cerr << terminal::color(terminal::error, true) << "Error:"
                  << terminal::color(terminal::reset, true) << ' ' << error.what() << '\n';
        return 1;
    }
}
