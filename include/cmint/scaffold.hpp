#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace cmint {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Files = std::map<std::string, std::string>;
using FileChanges = std::map<std::string, std::optional<std::string>>;

struct ProcessResult {
    int code;
    std::string output;
};

struct Toolchain {
    std::string id;
    std::string family;
    std::string compiler;
    std::string version;
    std::string architecture;
    std::string setup;
    std::string ninja;
};

struct DebuggerEnvironment {
    std::string host;
    std::string family;
    bool has_codelldb{};
    bool has_lldb_dap_ext{};
    bool has_cpptools{};
    bool has_vscode_extensions_dir{};
    std::string lldb_dap_path;
    std::string gdb_path;
};

struct DebuggerInfo {
    std::string kind;    // "codelldb", "lldb-dap", "gdb", "cppvsdbg", or "none"
    std::string path;    // verified binary path for "lldb-dap" / "gdb"; empty otherwise
    std::string detail;  // human-readable summary
    std::string warning; // non-empty actionable warning when no valid debugger is ready
};

enum class ErrorCode {
    ValidationError,
    NotFound,
    Conflict,
    ToolFailed,
    IoError,
    InternalError
};

class CmintError : public std::runtime_error {
    ErrorCode code_;
    std::string hint_;

public:
    CmintError(ErrorCode code, const std::string& message, std::string hint = {})
        : std::runtime_error(message), code_(code), hint_(std::move(hint)) {}
    ErrorCode code() const noexcept { return code_; }
    const std::string& hint() const noexcept { return hint_; }
};

struct UpgradeResult {
    std::string current_version;
    std::string target_version;
    bool update_available{};
};

std::string host_os();
std::string host_arch();
std::string environment(const std::string& name);
ProcessResult run(const std::vector<std::string>& arguments, const fs::path& cwd = {},
                  const std::map<std::string, std::string>& env_overrides = {},
                  int timeout_seconds = 0);
ProcessResult run_streaming(const std::vector<std::string>& arguments, const fs::path& cwd,
                             const std::map<std::string, std::string>& env_overrides,
                             const std::function<void(std::string_view)>& on_line);
int run_passthrough(const std::vector<std::string>& arguments, const fs::path& cwd = {},
                    const std::map<std::string, std::string>& env_overrides = {});
fs::path find_program(const std::string& name);
std::string find_compiler_launcher();
std::vector<Toolchain> discover_toolchains();
DebuggerInfo resolve_debugger(const DebuggerEnvironment& env);
DebuggerInfo discover_debugger(const std::string& family = "");
Json select_local(const std::vector<Toolchain>& tools, const std::string& id = "");
void doctor(bool check_update = false);
UpgradeResult upgrade_command(const std::string& requested_version, const std::string& install_dir,
                              bool check_only, bool yes, bool dry_run, bool force = false);
void ci_init_command(const fs::path& root, const Json& options, bool yes, bool dry_run);

std::string read_text(const fs::path& path);
fs::path resolve_project_root(const fs::path& start);
fs::path project_path(const fs::path& root, const std::string& name);
Json read_json(const fs::path& path);
Json project_config(const fs::path& root);
Json local_config(const fs::path& root);
std::string json_text(const Json& value);
Json default_config(const std::string& name);
std::string header_extension(const Json& config);
std::string source_extension(const Json& config);
std::string header_guard(const Json& config);
void validate_config(const Json& config);
Json dependency(const std::string& port, const std::string& package = "",
                const std::string& targets = "", const std::string& scope = "PRIVATE",
                const std::string& mode = "CONFIG");
std::optional<std::pair<std::string, std::string>> known_dependency_mapping(const std::string& port);
std::vector<std::string> split(const std::string& text, char delimiter);
std::string trim(std::string text);
class InputCancelled : public CmintError {
public:
    explicit InputCancelled(const std::string& message)
        : CmintError(ErrorCode::ValidationError, message,
                     "Pass --yes and required arguments for non-interactive execution.") {}
};

void set_json_mode(bool enabled) noexcept;
bool is_json_mode() noexcept;
using InputValidator = std::function<void(const std::string&)>;
std::string search_key(std::string text);
std::vector<std::string> matching(const std::vector<std::string>& items, const std::string& query,
                                  bool exact_first);
std::string pick(const std::vector<std::string>& items, const std::string& title,
                 std::string query = "", const std::string& fallback = "",
                 bool multiple = false, const InputValidator& validate = {},
                 const std::map<std::string, std::string>& details = {},
                 const std::string& description = "");
std::string input_value(const std::string& title, const std::string& fallback,
                        const std::vector<std::string>& choices = {},
                        const InputValidator& validate = {}, bool multiple = false,
                        const std::optional<std::string>& initial = std::nullopt, bool yes = false,
                        const std::map<std::string, std::string>& details = {},
                        const std::string& description = "");
std::string prompt(const std::string& label, const std::string& fallback,
                   const std::string& description = "");
bool confirm(const std::string& label, bool fallback,
             const std::string& description = "", bool danger = false);
Json wizard(Json config, bool editing);

void initialize_structure(Json& config);
void validate_structure(const Json& config);
Files render_structure(const Json& config);
void reconcile_structure(Json& config);
void structure_command(const fs::path& root, const std::string& action,
                       const std::string& entity, const std::string& name,
                       const Json& options, bool yes, bool dry_run);
void structure_command(const fs::path& root, const std::string& action,
                       const std::string& entity, const std::vector<std::string>& names,
                       const Json& options, bool yes, bool dry_run);
void status_command(const fs::path& root, bool sync, bool yes, bool dry_run, bool json_output);
void deps_command(const fs::path& root, const std::string& action,
                  const std::string& port, const Json& options,
                  bool yes, bool dry_run);
void vendor_command(const fs::path& root, const std::string& action,
                    const std::string& name, const Json& options,
                    bool yes, bool dry_run);
void validate_vendors(const Json& config);
std::string render_vendors(const Json& config);
std::string render_vendor_graph(const Json& config, const std::string& filter_name = "");
void tree_command(const fs::path& root, const Json& options);
std::string render_dependency_graph(const Json& config, const std::string& filter_port = "");
std::string normalize_source_path(std::string path);
std::string source_guard(const std::string& path);
std::string owned_source_banner();
std::string guarded_header(const Json& config, const std::string& path, const std::string& content);
std::pair<FileChanges, FileChanges> plan_header_guard_migration(const fs::path& root, const Json& config);

Files render_shared(const Json& config);
Files render_local(const Json& config, const Json& local);
Files render_seeds(const Json& config);

void begin_change_tracking();
std::vector<std::string> end_change_tracking();
void record_changed_file(const std::string& path);
void begin_warning_tracking();
std::vector<std::string> end_warning_tracking();
void record_warning(const std::string& message);
void begin_json_extra_tracking();
Json end_json_extra_tracking();
void record_json_extra(const std::string& key, const Json& value);

struct BuildOptions {
    bool build{};
    bool test{};
    bool fresh{};
    bool build_all{};
    std::string test_name;
    std::vector<std::string> explicit_targets;
};

struct HistoryFileRecord {
    std::string path;
    std::string kind; // "added", "modified", "removed"
    bool before_exists{};
    bool after_exists{};
    std::string before_hash;
    std::string after_hash;
    std::uint64_t before_size{};
    std::uint64_t after_size{};
    std::string before_blob;
    std::string after_blob;
    bool dirty{}; // live disk mismatch vs expected state
};

struct HistoryEntry {
    std::string id;
    std::uint64_t seq{};
    std::string timestamp;
    std::string command;
    std::string summary;
    std::vector<HistoryFileRecord> files;
    std::vector<std::string> skipped_external;
};

struct HistoryTimeline {
    fs::path root;
    std::string project_name;
    std::size_t max_entries{10};
    std::size_t cursor{}; // 0..entries.size(); undo targets entries[cursor-1], redo targets entries[cursor]
    std::vector<HistoryEntry> entries;
};

void save_project(const fs::path& root, const Json& config, const Json& local,
                  bool creating, bool dry_run, const FileChanges& source_changes = {},
                  const FileChanges& expected_sources = {}, const Json& expected_config = Json::object(),
                  bool skip_agents_seed = false, bool force_tool_configs = false);
void refresh_project(const fs::path& root, bool force, bool yes, bool dry_run);
HistoryTimeline load_history_timeline(const fs::path& root, bool check_dirty = true);
void undo_command(const fs::path& root, bool list, bool force, bool yes, bool dry_run,
                  bool json_output, int steps = 1);
void redo_command(const fs::path& root, bool list, bool force, bool yes, bool dry_run,
                  bool json_output, int steps = 1);
void sync_compile_commands(const fs::path& root);
void build_lifecycle(const fs::path& root, const BuildOptions& options);
void configure_project(const fs::path& root, bool build, bool test, const std::string& test_name = "");
int run_project(const fs::path& root, const std::string& target_query,
                const std::vector<std::string>& args, bool no_build, bool yes);
void clean_project(const fs::path& root, bool all, bool dry_run);
void install_project(const fs::path& root, const std::string& prefix, bool no_build);
void eject_project(const fs::path& root, bool yes, bool dry_run);
}
