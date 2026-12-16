#pragma once

#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <CLI/CLI.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cmint::cli_detail {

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
    std::string highlight_name(std::string row) const;

public:
    std::string make_group(std::string group, bool positional,
                           std::vector<const CLI::Option*> options) const override;
    std::string make_usage(const CLI::App* app, std::string name) const override;
    std::string make_option_usage(const CLI::Option* option) const override;
    std::string make_option(const CLI::Option* option, bool positional) const override;
    std::string make_subcommand(const CLI::App* command) const override;
    std::string make_help(const CLI::App* app, std::string name, CLI::AppFormatMode mode) const override;
};

bool has_json_flag(int argc, char** argv);
JsonErrorInfo classify_error(const std::exception& error);
void emit_json_error(const std::string& code, const std::string& message, const std::string& hint);
void run_json_write(const std::string& command_name, bool dry_run, bool as_json,
                    const std::function<void()>& fn, Json* extra_fields = nullptr);

std::string option_value(const std::string& value);
bool boolean(const std::string& value);
void set_value(Json& config, std::string key, const std::string& value);
Json load_local(const fs::path& root);
Json load_project(const fs::path& root);
Json edit_local(Json old, const LocalOptions& options);
void create_project(const NewOptions& options);
void pin_baseline(const fs::path& root, bool dry_run);
void format_command(const fs::path& project_directory, bool format_check);
void lint_command(const fs::path& project_directory);

void show_help(const CLI::App& app, const std::vector<std::string>& topic);
void print_completion(const CLI::App& app, const std::string& shell);

} // namespace cmint::cli_detail
