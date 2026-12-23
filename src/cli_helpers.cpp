#include "cli_internal.hpp"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace cmint::cli_detail {

namespace {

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
    if (has("not found on path"))
        return {"TOOL_FAILED",
                "Install the required tool (e.g. LLVM clang-format/clang-tidy) and ensure it is on PATH."};
    if (has("no compiler detected"))
        return {"TOOL_FAILED", "Install a C++ compiler and run 'cmint doctor'."};
    if (has("not a managed cmint project"))
        return {"NOT_FOUND", "Run inside a cmint project directory or pass -C <path>."};
    if (has("project is locked"))
        return {"CONFLICT", "Wait for any active cmint process to finish, or remove .cmint/lock if stale."};
    if (has("source still includes a file being removed"))
        return {"CONFLICT", "Update the referencing #include directives, or re-run with --force to remove anyway."};
    if (has("still linked by") || has("still has test") || has("still depended on by kit") ||
        has("used in --pch"))
        return {"CONFLICT", "Unlink or remove dependents first, or re-run with --force to clean them up automatically."};
    if (has("already exists") || has("refusing to overwrite") || has("must be new or empty") ||
        has("changed during this operation") || has("collision") || has("collides"))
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
        has("interactive input") || has("unknown/immutable") || has("expected true/false") ||
        has("ambiguous "))
        return {"VALIDATION_ERROR", "Check command arguments and project settings with 'cmint show'."};
    if (has("not found") || has("unknown ") || has("no executable") || has("no enabled tests") ||
        has("no unique") || has("no dependencies") || has("no vendors") || has("missing"))
        return {"NOT_FOUND", "Inspect available items with 'cmint tree --json' or 'cmint list <entity> --json'."};
    return {"INTERNAL_ERROR", "Rerun without --json for full details."};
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

} // namespace

bool has_json_flag(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--") break;
        if (arg == "--json") return true;
    }
    return false;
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

void run_json_write(const std::string& command_name, bool dry_run, bool as_json,
                    const std::function<void()>& fn, Json* extra_fields) {
    const auto [prev_cmd, cur_summary] = detail::current_history_invocation();
    detail::ScopedHistoryContext hist_ctx(command_name, cur_summary);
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
            begin_warning_tracking();
            begin_json_extra_tracking();
        }
        ~Guard() {
            if (active) {
                std::cout.rdbuf(previous);
                set_json_mode(prev_json);
                (void)end_change_tracking();
                (void)end_warning_tracking();
                (void)end_json_extra_tracking();
            }
        }
    } guard;
    fn();
    std::cout.rdbuf(guard.previous);
    set_json_mode(guard.prev_json);
    const auto changed = end_change_tracking();
    const auto warnings = end_warning_tracking();
    const auto tracked_extra = end_json_extra_tracking();
    guard.active = false;
    Json payload{
        {"ok", true},
        {"command", command_name},
        {"dryRun", dry_run},
        {"changedFiles", changed}
    };
    if (!warnings.empty()) {
        payload["warnings"] = warnings;
    }
    if (tracked_extra.is_object()) {
        for (const auto& [k, v] : tracked_extra.items()) payload[k] = v;
    }
    if (extra_fields && extra_fields->is_object()) {
        for (const auto& [k, v] : extra_fields->items()) payload[k] = v;
    }
    std::cout << json_text(payload) << std::flush;
}

std::string HelpFormatter::highlight_name(std::string row) const {
    const auto start = row.find_first_not_of(' ');
    if (start == std::string::npos) return row;
    const auto end = std::min({row.find("  ", start), row.find('\n', start), row.size()});
    row.insert(end, terminal::color(terminal::reset));
    row.insert(start, terminal::color(terminal::accent));
    return row;
}

std::string HelpFormatter::make_group(std::string group, bool positional,
                                      std::vector<const CLI::Option*> options) const {
    if (group == "OPTIONS") group = "Options";
    return Formatter::make_group(std::move(group), positional, std::move(options));
}

std::string HelpFormatter::make_usage(const CLI::App* app, std::string name) const {
    auto usage = Formatter::make_usage(app, std::move(name));
    if (usage.starts_with('\n')) usage.replace(0, 1, "Usage: ");
    if (usage.ends_with("\n\n")) usage.pop_back();
    return usage;
}

std::string HelpFormatter::make_option_usage(const CLI::Option* option) const {
    auto name = make_option_name(option, true);
    if (option->get_expected_max() > 1) name += "...";
    return option->get_required() ? "<" + name + ">" : "[" + name + "]";
}

std::string HelpFormatter::make_option(const CLI::Option* option, bool positional) const {
    return highlight_name(Formatter::make_option(option, positional));
}

std::string HelpFormatter::make_subcommand(const CLI::App* command) const {
    return highlight_name(Formatter::make_subcommand(command));
}

std::string HelpFormatter::make_help(const CLI::App* app, std::string name, CLI::AppFormatMode mode) const {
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

std::string option_value(const std::string& value) {
    return value.starts_with("--") || value == "-h" ? "Missing value before " + value : "";
}

bool boolean(const std::string& value) {
    if (value == "true" || value == "on") return true;
    if (value == "false" || value == "off") return false;
    throw CmintError(ErrorCode::ValidationError, "Expected true/false or on/off");
}

void set_value(Json& config, std::string key, const std::string& value) {
    if (key == "library-type") key = "libraryType";
    if (key == "header-guard") key = "headerGuard";
    if (key == "standard") {
        if (value != "17" && value != "20" && value != "23")
            throw CmintError(ErrorCode::ValidationError, "Standard must be 17, 20 or 23");
        config[key] = std::stoi(value);
    } else if (key == "tests" || key == "vcpkg") {
        config[key] = boolean(value);
    } else if (key == "apps") {
        config[key] = value == "-" ? std::vector<std::string>{} : split(value, ',');
    } else if (key == "name" || key == "version" || key == "libraryType" || key == "baseline" ||
               key == "headerGuard") {
        config[key] = key == "baseline" && value == "-" ? "" : value;
    } else {
        throw CmintError(ErrorCode::ValidationError, "Unknown/immutable setting: " + key + ". See cmint help.");
    }
    reconcile_structure(config);
    validate_config(config);
}

Json load_local(const fs::path& root) {
    return local_config(root);
}

Json load_project(const fs::path& root) {
    return project_config(root);
}

Json edit_local(Json old, const LocalOptions& options) {
    const bool interactive = !options.yes && !options.toolchain && !options.vcpkg_root &&
        !options.triplet && !options.build_type && !options.sanitizer && !options.lto && !options.launcher;
    Json local = old;
    bool refreshed_toolchain = false;
    if (interactive || options.toolchain || local.empty()) {
        refreshed_toolchain = true;
        const auto tools = discover_toolchains();
        if (tools.empty())
            throw CmintError(ErrorCode::ToolFailed, "No compiler detected; install a compiler and retry local");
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
    if (!refreshed_toolchain) {
        const auto dbg = discover_debugger(local.value("family", ""));
        local["debugger"] = dbg.kind;
        local["debuggerPath"] = dbg.path;
        if (!dbg.warning.empty()) {
            record_warning(dbg.warning);
            if (!is_json_mode()) std::cerr << "Warning: " << dbg.warning << '\n';
        }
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
                                         {"Debug", "Release", "RelWithDebInfo", "MinSizeRel"},
                                         {}, false, std::nullopt, false,
                                         {{"Debug", "No optimizations, full debug symbols (best for stepping in debugger)"},
                                          {"Release", "Full optimization, no debug symbols (best for production speed)"},
                                          {"RelWithDebInfo", "Optimized with debug symbols (best for profiling & crash dumps)"},
                                          {"MinSizeRel", "Optimized for smallest binary size"}},
                                         "Sets CMAKE_BUILD_TYPE for your machine-local preset.");
        local["sanitizer"] = sanitizer();
        local["lto"] = confirm("Enable checked LTO", local.at("lto"),
                               "Link-Time Optimization can shrink binaries and improve runtime speed, at the cost of slower links.");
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
        std::vector<std::pair<std::string, std::string>> rows{
            {"Destination", root.string()},
            {"Name", config.at("name").get<std::string>()},
            {"Namespace", config.at("namespace").get<std::string>()},
            {"Version", config.at("version").get<std::string>()},
            {"Layout", config.at("layout").get<std::string>()},
            {"Standard", "C++" + std::to_string(config.at("standard").get<int>())},
            {"Extensions", header_extension(config) + " / " + source_extension(config)},
            {"Header guard", header_guard(config) == "pragma" ? "#pragma once" : "include guard"},
            {"Core library", config.at("layout") == "app" ? "none" : config.at("libraryType").get<std::string>()},
            {"Smoke test", config.at("tests").get<bool>() ? "on" : "off"},
            {"vcpkg", config.at("vcpkg").get<bool>() ? "on" : "off"},
        };
        for (const auto& app : config.at("apps"))
            rows.push_back({"Executable", app.get<std::string>()});
        for (const auto& dep : config.at("dependencies"))
            rows.push_back({"vcpkg port", dep.at("port").get<std::string>()});
        tui::print_review_card("Review project", rows);
        if (!confirm(options.dry_run ? "Preview this project" : "Generate this project", true,
                     options.dry_run ? "Prints planned files without touching the destination directory."
                                     : "Creates the project scaffold, CMake files, and IDE presets at the destination above."))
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

void format_command(const fs::path& project_directory, bool format_check) {
    const auto root = resolve_project_root(project_directory);
    const auto config = load_project(root);
    if (config.at("files").empty()) return;
    const auto tool = find_program("clang-format");
    if (tool.empty()) throw CmintError(ErrorCode::ToolFailed, "clang-format not found on PATH; install LLVM first");
    std::vector<std::string> base_args{tool.string(), "--style=file"};
    if (format_check) { base_args.push_back("--dry-run"); base_args.push_back("--Werror"); }
    else base_args.push_back("-i");
    std::vector<std::pair<std::string, std::string>> before_snapshots;
    if (!format_check) {
        for (const auto& file : config.at("files")) {
            const auto rel = file.at("path").get<std::string>();
            const auto full = project_path(root, rel);
            if (fs::is_regular_file(full)) {
                before_snapshots.emplace_back(rel, read_text(full));
            }
        }
    }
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
    if (!format_check && !before_snapshots.empty()) {
        std::vector<detail::HistoryFileDelta> deltas;
        for (auto& [rel, before_bytes] : before_snapshots) {
            const auto full = project_path(root, rel);
            if (!fs::is_regular_file(full)) continue;
            auto after_bytes = read_text(full);
            if (after_bytes != before_bytes) {
                deltas.push_back({std::move(rel), std::move(before_bytes), std::move(after_bytes)});
            }
        }
        if (!deltas.empty()) {
            detail::record_history_deltas(root, "format", "", deltas);
        }
    }
    if (failed) throw CmintError(ErrorCode::ToolFailed, "clang-format failed; see diagnostics above");
}

void lint_command(const fs::path& project_directory) {
    const auto root = resolve_project_root(project_directory);
    const auto config = load_project(root);
    const auto tool = find_program("clang-tidy");
    if (tool.empty()) throw CmintError(ErrorCode::ToolFailed, "clang-tidy not found on PATH; install LLVM first");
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
    if (failed) throw CmintError(ErrorCode::ToolFailed, "clang-tidy failed; see diagnostics above");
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

} // namespace cmint::cli_detail
