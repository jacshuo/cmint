#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cmint {
std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw CmintError(ErrorCode::IoError, "Cannot read " + path.string());
    std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) throw CmintError(ErrorCode::IoError, "Read failed: " + path.string());
    return text;
}

Json read_json(const fs::path& path) {
    try {
        return Json::parse(read_text(path));
    } catch (const Json::exception& error) {
        throw CmintError(ErrorCode::ValidationError,
                         "Invalid JSON in " + path.string() + ": " + error.what());
    }
}

namespace {
fs::path normalize_root(const fs::path& input) {
    auto p = fs::absolute(input).lexically_normal();
    while (p.filename().empty() && p.has_parent_path() && p != p.root_path()) {
        p = p.parent_path();
    }
    return p;
}

bool is_redirect(const fs::path& path) {
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(path, ec)) && !ec;
#endif
}

fs::path checked_path(const fs::path& root, const std::string& name) {
    if (is_redirect(root))
        throw CmintError(ErrorCode::IoError, "Refusing symlink/reparse point: " + root.string());
    const fs::path relative(name);
    if (relative.empty() || relative.is_absolute() || relative.has_root_name() ||
        name.find('\\') != std::string::npos)
        throw CmintError(ErrorCode::IoError, "Unsafe managed path: " + name);
    fs::path path = root;
    for (const auto& part : relative) {
        if (part.empty()) continue;
        if (part == "." || part == ".." || part.string().find(':') != std::string::npos)
            throw CmintError(ErrorCode::IoError, "Unsafe managed path: " + name);
        path /= part;
        if (is_redirect(path))
            throw CmintError(ErrorCode::IoError, "Refusing symlink/reparse point: " + path.string());
    }
    return path;
}

std::string random_hex_128() {
    std::random_device rd;
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) {
        out << std::setw(8) << rd();
    }
    return out.str();
}

void atomic_write(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    fs::path temporary;
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 16; ++attempt) {
        temporary = path;
        temporary += ".cmint-" + random_hex_128() + ".tmp";
        handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) break;
        const auto err = GetLastError();
        if (err != ERROR_FILE_EXISTS)
            throw CmintError(ErrorCode::IoError,
                             "Cannot write " + temporary.string() + " (Windows error " + std::to_string(err) + ")");
    }
    if (handle == INVALID_HANDLE_VALUE)
        throw CmintError(ErrorCode::Conflict, "Temporary file collision: " + temporary.string());
    try {
        std::size_t offset = 0;
        while (offset < content.size()) {
            const DWORD chunk = static_cast<DWORD>(
                std::min<std::size_t>(content.size() - offset, 1u << 20));
            DWORD written = 0;
            if (!WriteFile(handle, content.data() + offset, chunk, &written, nullptr) || written != chunk) {
                const auto err = GetLastError();
                CloseHandle(handle);
                handle = INVALID_HANDLE_VALUE;
                throw CmintError(ErrorCode::IoError,
                                 "Write failed: " + temporary.string() + " (Windows error " + std::to_string(err) + ")");
            }
            offset += written;
        }
        FlushFileBuffers(handle);
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw CmintError(ErrorCode::IoError,
                             "Cannot replace " + path.string() +
                             " (Windows error " + std::to_string(GetLastError()) + ")");
    } catch (...) {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        std::error_code error;
        fs::remove(temporary, error);
        if (error) std::cerr << "Cleanup failed for " << temporary << ": " << error.message() << '\n';
        throw;
    }
#else
    mode_t mode = 0644;
    struct stat st{};
    if (::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        mode = st.st_mode & 0777;
    }
    int fd = -1;
    int open_Flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    open_Flags |= O_NOFOLLOW;
#endif
    for (int attempt = 0; attempt < 16; ++attempt) {
        temporary = path;
        temporary += ".cmint-" + random_hex_128() + ".tmp";
        fd = ::open(temporary.c_str(), open_Flags, mode);
        if (fd >= 0) break;
        if (errno != EEXIST)
            throw CmintError(ErrorCode::IoError,
                             "Cannot write " + temporary.string() + ": " + std::strerror(errno));
    }
    if (fd < 0)
        throw CmintError(ErrorCode::Conflict, "Temporary file collision: " + temporary.string());
    try {
        std::size_t offset = 0;
        while (offset < content.size()) {
            const ssize_t n = ::write(fd, content.data() + offset, content.size() - offset);
            if (n < 0) {
                if (errno == EINTR) continue;
                const int err = errno;
                ::close(fd);
                fd = -1;
                throw CmintError(ErrorCode::IoError,
                                 "Write failed: " + temporary.string() + ": " + std::strerror(err));
            }
            offset += static_cast<std::size_t>(n);
        }
        (void)::fsync(fd);
        if (::close(fd) != 0) {
            fd = -1;
            throw CmintError(ErrorCode::IoError, "Write failed: " + temporary.string());
        }
        fd = -1;
        fs::rename(temporary, path);
    } catch (...) {
        if (fd >= 0) ::close(fd);
        std::error_code error;
        fs::remove(temporary, error);
        if (error) std::cerr << "Cleanup failed for " << temporary << ": " << error.message() << '\n';
        throw;
    }
#endif
}

Files load_state(const fs::path& path) {
    if (!fs::exists(path)) return {};
    const auto state = read_json(path);
    if (state.at("schema") != 1)
        throw CmintError(ErrorCode::ValidationError, "Unsupported managed state schema");
    return state.at("files").get<Files>();
}

struct Lock {
    fs::path path;
    explicit Lock(const fs::path& root) : path(root / ".cmint/lock") {
        std::error_code dir_ec;
        fs::create_directories(path.parent_path(), dir_ec);
        if (dir_ec)
            throw CmintError(ErrorCode::IoError, "Cannot create lock directory parent: " + dir_ec.message());
        std::error_code lock_ec;
        const bool created = fs::create_directory(path, lock_ec);
        if (!created) {
            if (!lock_ec || lock_ec == std::errc::file_exists || fs::exists(fs::symlink_status(path))) {
                throw CmintError(ErrorCode::Conflict,
                                 "Project is locked. If a previous process crashed, verify it is stopped,\n"
                                 "then remove the empty .cmint/lock directory and retry.");
            }
            throw CmintError(ErrorCode::IoError, "Cannot acquire project lock: " + lock_ec.message());
        }
    }
    ~Lock() {
        std::error_code error;
        fs::remove(path, error);
        if (error) std::cerr << "Cannot release project lock: " << error.message() << '\n';
    }
};
}

fs::path resolve_project_root(const fs::path& start) {
    const auto original = normalize_root(start);
    std::error_code ec;
    if (!fs::exists(original, ec)) return original;
    auto current = fs::is_regular_file(original, ec) ? original.parent_path() : original;
    for (;;) {
        const auto meta = current / ".cmint";
        if (fs::exists(meta, ec)) {
            return fs::is_regular_file(meta / "state.json", ec) ? current : original;
        }
        const auto parent = current.parent_path();
        if (parent.empty() || parent == current) break;
        current = parent;
    }
    return original;
}

fs::path project_path(const fs::path& root, const std::string& name) {
    return checked_path(normalize_root(root), name);
}

Json project_config(const fs::path& root) {
    const auto resolved = resolve_project_root(root);
    const auto files = load_state(project_path(resolved, ".cmint/state.json"));
    const auto found = files.find(".cmint/project.json");
    if (found == files.end())
        throw CmintError(ErrorCode::NotFound, "Not a managed cmint project: " + resolved.string());
    auto config = Json::parse(found->second);
    validate_config(config);
    initialize_structure(config);
    validate_config(config);
    return config;
}

Json local_config(const fs::path& root) {
    const auto resolved = resolve_project_root(root);
    const auto files = load_state(project_path(resolved, ".cmint/local-state.json"));
    const auto found = files.find(".cmint/local.json");
    return found == files.end() ? Json::object() : Json::parse(found->second);
}

namespace {
thread_local bool g_tracking_changes = false;
thread_local std::vector<std::string> g_tracked_changes;
thread_local bool g_tracking_warnings = false;
thread_local std::vector<std::string> g_tracked_warnings;
}

void begin_change_tracking() {
    g_tracking_changes = true;
    g_tracked_changes.clear();
}

std::vector<std::string> end_change_tracking() {
    g_tracking_changes = false;
    auto result = std::move(g_tracked_changes);
    g_tracked_changes.clear();
    return result;
}

void record_changed_file(const std::string& path) {
    if (!g_tracking_changes) return;
    if (std::find(g_tracked_changes.begin(), g_tracked_changes.end(), path) == g_tracked_changes.end())
        g_tracked_changes.push_back(path);
}

void begin_warning_tracking() {
    g_tracking_warnings = true;
    g_tracked_warnings.clear();
}

std::vector<std::string> end_warning_tracking() {
    g_tracking_warnings = false;
    auto result = std::move(g_tracked_warnings);
    g_tracked_warnings.clear();
    return result;
}

void record_warning(const std::string& message) {
    if (!g_tracking_warnings || message.empty()) return;
    if (std::find(g_tracked_warnings.begin(), g_tracked_warnings.end(), message) == g_tracked_warnings.end())
        g_tracked_warnings.push_back(message);
}

void save_project(const fs::path& destination, const Json& input, const Json& local,
                  bool creating, bool dry_run, const FileChanges& source_changes,
                  const FileChanges& expected_sources, const Json& expected_config,
                  bool skip_agents_seed) {
    auto config = input;
    initialize_structure(config);
    validate_config(config);
    const auto root = creating
        ? normalize_root(destination)
        : resolve_project_root(destination);
    if (is_redirect(root))
        throw CmintError(ErrorCode::IoError, "Refusing symlink/reparse point: " + root.string());
    if (creating && fs::exists(root) && (!fs::is_directory(root) || !fs::is_empty(root)))
        throw CmintError(ErrorCode::Conflict, "Destination must be new or empty: " + root.string());
    if (!creating && !fs::is_regular_file(checked_path(root, ".cmint/state.json")))
        throw CmintError(ErrorCode::NotFound, "Not a managed cmint project: " + root.string());
    if (!creating) {
        const auto previous = project_config(root);
        if (previous.at("namespace") != config.at("namespace") || previous.at("layout") != config.at("layout"))
            throw CmintError(ErrorCode::ValidationError,
                             "Namespace/layout are fixed after creation to protect user C++ sources");
    }
    const auto shared = render_shared(config);
    const auto machine = render_local(config, local);
    const auto seeds = render_seeds(config);

    const bool root_existed_before = fs::exists(root);
    bool committed = false;
    struct CreationCleanup {
        fs::path root;
        bool active;
        bool root_existed;
        bool* committed;
        ~CreationCleanup() {
            if (!active || *committed) return;
            std::error_code ec;
            if (fs::is_directory(root / ".cmint", ec) && fs::is_empty(root / ".cmint", ec))
                fs::remove(root / ".cmint", ec);
            if (!root_existed && fs::is_directory(root, ec) && fs::is_empty(root, ec))
                fs::remove(root, ec);
        }
    } creation_cleanup{root, creating && !dry_run, root_existed_before, &committed};

    std::optional<Lock> lock;
    if (!dry_run) {
        checked_path(root, ".cmint/lock");
        lock.emplace(root);
    }
    if (!expected_config.empty() && project_config(root) != expected_config)
        throw CmintError(ErrorCode::Conflict,
                         "Project metadata changed during this operation; retry against the latest state");
    for (const auto& [name, expected] : expected_sources) {
        const auto path = checked_path(root, name);
        std::optional<std::string> actual;
        if (fs::exists(path)) {
            bool is_case_rename_source = false;
            if (!expected.has_value()) {
                const auto lower_name = detail::to_lower_copy(name);
                for (const auto& [chg_name, chg_val] : source_changes) {
                    if (!chg_val.has_value() && chg_name != name &&
                        detail::to_lower_copy(chg_name) == lower_name) {
                        std::error_code ec;
                        const auto old_p = checked_path(root, chg_name);
                        if (fs::exists(old_p, ec) && fs::equivalent(old_p, path, ec) && !ec) {
                            is_case_rename_source = true;
                            break;
                        }
                    }
                }
            }
            if (!is_case_rename_source) actual = read_text(path);
        }
        if (actual != expected)
            throw CmintError(ErrorCode::Conflict,
                             "Source changed during this operation: " + name + ". Retry after saving your edits.");
    }
    const auto state_path = checked_path(root, ".cmint/state.json");
    const auto old_shared = load_state(state_path);
    const auto old_local = load_state(checked_path(root, ".cmint/local-state.json"));
    std::set<std::string> seeded;
    if (fs::exists(state_path)) seeded = read_json(state_path).value("seeded", std::set<std::string>{});
    Files previous = old_shared;
    previous.insert(old_local.begin(), old_local.end());
    Files next = shared;
    next.insert(machine.begin(), machine.end());
    bool overwritten = false;
    for (const auto& [name, content] : previous) {
        const auto path = checked_path(root, name);
        if (fs::exists(path) && !fs::is_regular_file(path))
            throw CmintError(ErrorCode::IoError, "Managed path is not a regular file: " + name);
        if (!fs::exists(path) || read_text(path) != content) overwritten = true;
    }

    // Track case-folded removals so case-only renames (e.g. src/Foo.cxx -> src/foo.cxx) work on
    // case-insensitive filesystems without tripping unowned-file checks or skipping the rewrite.
    std::set<std::string> removed_lower;
    for (const auto& [name, content] : source_changes) {
        if (!content) removed_lower.insert(detail::to_lower_copy(name));
    }

    for (const auto& [name, content] : next) {
        const auto path = checked_path(root, name);
        if (!previous.contains(name) && fs::exists(path) &&
            !removed_lower.contains(detail::to_lower_copy(name)))
            throw CmintError(ErrorCode::Conflict, "Refusing to overwrite an unowned file: " + name);
        (void)content;
    }
    for (const auto& [name, content] : seeds) {
        const auto path = checked_path(root, name);
        if (skip_agents_seed && name == "AGENTS.md") {
            seeded.insert(name);
            continue;
        }
        if (!seeded.contains(name) && !fs::exists(path) && !source_changes.contains(name)) {
            next.emplace(name, content);
        } else if (name == ".clangd" && fs::is_regular_file(path)) {
            const auto existing = read_text(path);
            // Only migrate the unmodified legacy seed; custom editor settings are user-owned.
            if (existing == "CompileFlags:\n  CompilationDatabase: build/local\n" ||
                existing == "CompileFlags:\r\n  CompilationDatabase: build/local\r\n")
                next.emplace(name, content);
        }
        seeded.insert(name);
    }
    for (const auto& [name, content] : source_changes) {
        checked_path(root, name);
        if (previous.contains(name) || shared.contains(name) || machine.contains(name) ||
            (!name.starts_with("src/") && !name.starts_with("include/") &&
             !name.starts_with("apps/") && !name.starts_with("libraries/") && !name.starts_with("tests/")))
            throw CmintError(ErrorCode::ValidationError,
                             "Source operation cannot modify managed/non-source path: " + name);
        if (content) next[name] = *content;
        seeded.insert(name);
    }
    for (const auto& f : config.at("files")) {
        const auto name = f.at("path").get<std::string>();
        const auto path = checked_path(root, name);
        if (!next.contains(name) && !fs::is_regular_file(path))
            throw CmintError(ErrorCode::NotFound,
                             "Registered source missing: " + name + ". Restore it or use cmint remove file.");
    }
    next[".cmint/state.json"] = json_text(Json{
        {"$comment", "cmint database. DO NOT EDIT OR DELETE. Must be committed with project.json and cmake/."},
        {"schema", 1}, {"files", shared}, {"seeded", seeded}});
    if (!machine.empty())
        next[".cmint/local-state.json"] = json_text(Json{
            {"$comment", "cmint machine-local database. DO NOT EDIT OR DELETE. Git-ignored."},
            {"schema", 1}, {"files", machine}});

    std::map<std::string, std::optional<std::string>> changes;
    for (const auto& [name, content] : next) {
        const auto path = checked_path(root, name);
        const bool case_renamed = !source_changes.contains(name)
            ? false
            : removed_lower.contains(detail::to_lower_copy(name));
        if (case_renamed || !fs::exists(path) || read_text(path) != content) changes[name] = content;
    }
    for (const auto& [name, content] : previous) {
        if (!next.contains(name)) changes[name] = std::nullopt;
        (void)content;
    }
    for (const auto& [name, content] : source_changes)
        if (!content) changes[name] = std::nullopt;
    if (machine.empty() && fs::exists(checked_path(root, ".cmint/local-state.json")))
        changes[".cmint/local-state.json"] = std::nullopt;
    for (const auto& [name, content] : changes) {
        record_changed_file(name);
        std::cout << (dry_run ? "[dry-run] " : "") << (content ? "write  " : "remove ") << name << '\n';
    }
    if (dry_run) return;

    // Order mutations safely:
    // 1. Removals first (so case-only renames on macOS/Windows remove OldCase before writing newcase)
    // 2. Regular/managed writes next
    // 3. State databases (.cmint/local-state.json, .cmint/state.json) committed LAST
    std::vector<std::string> commit_order;
    commit_order.reserve(changes.size());
    auto is_state_db = [](const std::string& name) {
        return name == ".cmint/state.json" || name == ".cmint/local-state.json";
    };
    for (const auto& [name, content] : changes)
        if (!content && !is_state_db(name)) commit_order.push_back(name);
    for (const auto& [name, content] : changes)
        if (content && !is_state_db(name)) commit_order.push_back(name);
    for (const auto& [name, content] : changes)
        if (is_state_db(name)) commit_order.push_back(name);

    std::map<std::string, std::optional<std::string>> backups;
    for (const auto& name : commit_order) {
        const auto path = checked_path(root, name);
        // For case-only renames on case-insensitive FS, avoid capturing the pre-removal file under
        // the new-case name too (which would restore two copies on rollback).
        const bool same_inode_as_removed = changes.at(name).has_value() &&
            removed_lower.contains(detail::to_lower_copy(name)) &&
            !changes.contains(name + "\0"); // marker: check if exact case exists on disk
        bool exact_exists = fs::exists(path);
        if (exact_exists && same_inode_as_removed) {
            // Check parent directory entries for an exact-case match
            exact_exists = false;
            std::error_code dir_ec;
            for (const auto& entry : fs::directory_iterator(path.parent_path(), dir_ec)) {
                if (entry.path().filename() == path.filename()) {
                    exact_exists = true;
                    break;
                }
            }
        }
        backups[name] = exact_exists ? std::optional(read_text(path)) : std::nullopt;
    }
    std::vector<std::string> completed;
    try {
        for (const auto& name : commit_order) {
            const auto& content = changes.at(name);
            const auto path = checked_path(root, name);
            if (content) atomic_write(path, *content);
            else fs::remove(path);
            completed.push_back(name);
        }
    } catch (const std::exception& error) {
        std::string failures;
        for (auto it = completed.rbegin(); it != completed.rend(); ++it) {
            try {
                const auto path = checked_path(root, *it);
                if (backups.at(*it)) atomic_write(path, *backups.at(*it));
                else fs::remove(path);
            } catch (const std::exception& rollback) {
                failures += "\nRollback failed for " + *it + ": " + rollback.what();
            }
        }
        throw CmintError(ErrorCode::IoError, "Update failed: " + std::string(error.what()) + failures);
    }
    committed = true;
    for (const auto& name : commit_order) {
        if (changes.at(name).has_value()) continue;
        std::error_code ec;
        auto parent = checked_path(root, name).parent_path();
        while (!parent.empty() && parent != root && fs::is_directory(parent, ec) && !ec &&
               fs::is_empty(parent, ec) && !ec) {
            if (!fs::remove(parent, ec) || ec) break;
            parent = parent.parent_path();
        }
    }
    std::cout << (changes.empty() ? "Already up to date.\n" : "Project saved: " + root.string() + "\n");
    if (overwritten) std::cerr << "Warning: manually changed/missing managed files were overwritten or regenerated.\n";
}

void sync_compile_commands(const fs::path& root) {
    const auto source = checked_path(root, "build/local/compile_commands.json");
    const auto commands = read_json(source);
    if (!commands.is_array() || commands.empty())
        throw CmintError(ErrorCode::ValidationError, "Empty or invalid compile database");
    for (const auto& entry : commands) {
        const auto text_field = [&](const char* name) {
            return entry.contains(name) && entry.at(name).is_string() &&
                   !entry.at(name).get_ref<const std::string&>().empty();
        };
        bool valid = entry.is_object() && text_field("directory") && text_field("file") &&
                     (entry.contains("command") || entry.contains("arguments"));
        if (entry.contains("command")) valid = valid && text_field("command");
        if (entry.contains("arguments")) {
            const auto& arguments = entry.at("arguments");
            valid = valid && arguments.is_array() && !arguments.empty() &&
                    std::all_of(arguments.begin(), arguments.end(), [](const Json& argument) {
                        return argument.is_string();
                    }) && !arguments.front().get_ref<const std::string&>().empty();
        }
        if (!valid)
            throw CmintError(ErrorCode::ValidationError,
                             "Empty or invalid compile database entry in " + source.string());
    }
    atomic_write(checked_path(root, "compile_commands.json"), json_text(commands));
}

void configure_project(const fs::path& input_root, bool build, bool test, const std::string& test_name) {
    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    validate_config(config);
    if (test && !config.at("tests").get<bool>())
        throw CmintError(ErrorCode::ValidationError,
                         "Tests are disabled. Run: cmint set <directory> tests true");
    std::string test_target;
    if (test) {
        bool available = false;
        for (const auto& entry : config.value("testCases", Json::array())) {
            if (!test_name.empty() && entry.at("name") != test_name) continue;
            if (entry.at("enabled") == false) continue;
            available = true;
            if (!test_name.empty())
                test_target = entry.at("type") == "unit" ? entry.at("runner") : entry.at("target");
        }
        if (!available)
            throw CmintError(ErrorCode::NotFound,
                             "No enabled tests match; use list test and edit test --enabled true");
    }
    const auto local = local_config(root);
    if (local.empty())
        throw CmintError(ErrorCode::ValidationError, "Run cmint local before configuring this machine");
    if (local.at("host") != host_os())
        throw CmintError(ErrorCode::ValidationError,
                         "Local configuration belongs to another OS. Run cmint local <directory>");
    if (config.at("vcpkg").get<bool>()) {
        const auto vcpkg = local.value("vcpkgRoot", environment("VCPKG_ROOT"));
        const auto effective = vcpkg.empty() ? environment("VCPKG_ROOT") : vcpkg;
        if (effective.empty() || !fs::exists(fs::path(effective) / "scripts/buildsystems/vcpkg.cmake"))
            throw CmintError(ErrorCode::ValidationError,
                             "Set a valid vcpkg root: cmint local <directory> --vcpkg-root <path>");
    }
    auto execute = [&](const std::vector<std::string>& arguments) {
        std::cout << "Running:";
        for (const auto& argument : arguments) std::cout << ' ' << argument;
        std::cout << "\n(Build output follows when the command finishes.)\n" << std::flush;
        const auto result = run(arguments, root);
        std::cout << result.output;
        if (result.code != 0)
            throw CmintError(ErrorCode::ToolFailed,
                             arguments.front() + " failed with exit code " + std::to_string(result.code));
    };
    save_project(root, config, local, false, false);
    // A changed compiler/triplet must not reuse a cache for a different ABI.
    execute({"cmake", "--fresh", "--preset", "local"});
    sync_compile_commands(root);
    if (build || test) {
        std::vector<std::string> arguments{"cmake", "--build", "--preset", "local"};
        if (!test_target.empty()) arguments.insert(arguments.end(), {"--target", test_target});
        execute(arguments);
    }
    if (test) {
        std::vector<std::string> arguments{"ctest", "--preset", "local", "--no-tests=error"};
        if (!test_name.empty()) arguments.insert(arguments.end(), {"-R", "^" + test_name + "$"});
        execute(arguments);
    }
}

int run_project(const fs::path& input_root, const std::string& target_query,
                const std::vector<std::string>& args, bool no_build, bool yes) {
    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    validate_config(config);
    std::vector<std::string> executables;
    for (const auto& t : config.at("targets")) {
        if (t.at("kind") == "EXECUTABLE" && !t.value("test", false))
            executables.push_back(t.at("name").get<std::string>());
    }
    if (executables.empty())
        throw CmintError(ErrorCode::NotFound, "No executable targets in this project.");

    std::string selected;
    if (target_query.empty()) {
        if (executables.size() == 1) {
            selected = executables.front();
        } else {
            if (yes)
                throw CmintError(ErrorCode::ValidationError,
                                 "Multiple executables exist; specify a target name with --yes, or omit --yes to select interactively.");
            selected = pick(executables, "Select executable to run");
        }
    } else {
        const auto exact = std::find(executables.begin(), executables.end(), target_query);
        if (exact != executables.end()) {
            selected = *exact;
        } else {
            const auto matches = matching(executables, target_query, true);
            if (matches.size() == 1) {
                selected = matches.front();
            } else {
                if (yes)
                    throw CmintError(matches.empty() ? ErrorCode::NotFound : ErrorCode::ValidationError,
                                     matches.empty()
                                         ? "Unknown executable target: " + target_query
                                         : "Ambiguous executable target: " + target_query);
                selected = pick(executables, "Select executable to run", target_query);
            }
        }
    }

    if (!no_build) {
        const auto local = local_config(root);
        if (local.empty())
            throw CmintError(ErrorCode::ValidationError, "Run cmint local before building this machine");
        if (local.at("host") != host_os())
            throw CmintError(ErrorCode::ValidationError,
                             "Local configuration belongs to another OS. Run cmint local");
        if (!fs::is_regular_file(checked_path(root, "build/local/CMakeCache.txt"))) {
            configure_project(root, false, false);
        } else {
            save_project(root, config, local, false, false);
        }
        const std::vector<std::string> build_cmd{"cmake", "--build", "--preset", "local", "--target", selected};
        std::cout << "Running:";
        for (const auto& arg : build_cmd) std::cout << ' ' << arg;
        std::cout << '\n' << std::flush;
        const auto build_result = run(build_cmd, root);
        if (!build_result.output.empty()) std::cout << build_result.output;
        if (build_result.code != 0)
            throw CmintError(ErrorCode::ToolFailed,
                             "cmake failed with exit code " + std::to_string(build_result.code));
    }

    const std::string ext = host_os() == "Windows" ? ".exe" : "";
    const auto binary = checked_path(root, "build/local/bin/" + selected + ext);
    if (!fs::is_regular_file(binary))
        throw CmintError(ErrorCode::NotFound,
                         "Executable not built yet: " + binary.string() +
                         ". Run 'cmint build' or omit --no-build.");

    std::vector<std::string> cmd{binary.string()};
    cmd.insert(cmd.end(), args.begin(), args.end());
    return run_passthrough(cmd, root);
}

void clean_project(const fs::path& input_root, bool all, bool dry_run) {
    const auto root = resolve_project_root(input_root);
    (void)project_config(root);
    std::vector<std::string> targets{"build", "compile_commands.json"};
    if (all) targets.push_back("vcpkg_installed");
    bool found_any = false;
    for (const auto& relative : targets) {
        const auto path = checked_path(root, relative);
        std::error_code ec;
        if (!fs::exists(path, ec)) continue;
        found_any = true;
        record_changed_file(relative);
        std::cout << (dry_run ? "[dry-run] " : "") << "remove " << relative << '\n';
        if (!dry_run) {
            fs::remove_all(path, ec);
            if (ec) throw CmintError(ErrorCode::IoError, "Cannot remove " + path.string() + ": " + ec.message());
        }
    }
    if (!found_any) std::cout << "Already clean.\n";
}

void install_project(const fs::path& input_root, const std::string& prefix_arg, bool no_build) {
    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    validate_config(config);
    const auto local = local_config(root);
    if (local.empty())
        throw CmintError(ErrorCode::ValidationError, "Run cmint local before installing this machine");
    if (local.at("host") != host_os())
        throw CmintError(ErrorCode::ValidationError,
                         "Local configuration belongs to another OS. Run cmint local");

    const auto build_dir = checked_path(root, "build/local");
    if (!no_build) {
        if (!fs::is_regular_file(build_dir / "CMakeCache.txt")) {
            configure_project(root, true, false);
        } else {
            save_project(root, config, local, false, false);
            const std::vector<std::string> build_cmd{"cmake", "--build", "--preset", "local"};
            std::cout << "Running:";
            for (const auto& arg : build_cmd) std::cout << ' ' << arg;
            std::cout << '\n' << std::flush;
            const auto build_result = run(build_cmd, root);
            if (!build_result.output.empty()) std::cout << build_result.output;
            if (build_result.code != 0)
                throw CmintError(ErrorCode::ToolFailed,
                                 "cmake build failed with exit code " + std::to_string(build_result.code));
        }
    } else if (!fs::is_regular_file(build_dir / "CMakeCache.txt")) {
        throw CmintError(ErrorCode::ValidationError,
                         "Project is not configured/built yet. Run 'cmint build' or omit --no-build.");
    }

    const auto destination = prefix_arg.empty()
        ? (root / "dist" / config.at("name").get<std::string>()).lexically_normal()
        : normalize_root(fs::path(prefix_arg));
    const std::vector<std::string> install_cmd{"cmake", "--install", build_dir.string(), "--prefix", destination.string()};
    std::cout << "Running:";
    for (const auto& arg : install_cmd) std::cout << ' ' << arg;
    std::cout << '\n' << std::flush;
    const auto result = run(install_cmd, root);
    if (!result.output.empty()) std::cout << result.output;
    if (result.code != 0)
        throw CmintError(ErrorCode::ToolFailed,
                         "cmake install failed with exit code " + std::to_string(result.code));
    std::cout << "Installed to: " << destination.string() << '\n';
}

namespace {
std::string strip_generated_header(std::string text, const std::string& prefix) {
    if (text.starts_with(prefix + "\r\n")) return text.substr(prefix.size() + 2);
    if (text.starts_with(prefix + "\n")) return text.substr(prefix.size() + 1);
    return text;
}

std::string replace_all(std::string text, const std::string& from, const std::string& to) {
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}
}

void eject_project(const fs::path& input_root, bool yes, bool dry_run) {
    const auto root = resolve_project_root(input_root);
    (void)project_config(root);
    if (is_redirect(root))
        throw CmintError(ErrorCode::IoError, "Refusing symlink/reparse point: " + root.string());
    if (!yes && !dry_run) {
        if (!confirm("Eject this project from cmint? (.cmint/ will be removed and CMake files become user-owned)", false))
            throw InputCancelled("Eject cancelled.");
    }

    std::optional<Lock> lock;
    if (!dry_run) {
        checked_path(root, ".cmint/lock");
        lock.emplace(root);
    }

    Files writes;
    const auto managed_cmake = checked_path(root, ".cmint/cmake");
    if (fs::is_directory(managed_cmake)) {
        std::vector<fs::path> entries;
        for (const auto& entry : fs::recursive_directory_iterator(managed_cmake)) {
            if (is_redirect(entry.path()))
                throw CmintError(ErrorCode::IoError,
                                 "Refusing symlink/reparse point: " + entry.path().string());
            if (entry.is_regular_file()) entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& file : entries) {
            const auto rel = fs::relative(file, managed_cmake).generic_string();
            checked_path(root, ".cmint/cmake/" + rel);
            const std::string dest_rel = "cmake/" + rel;
            const auto dest_path = checked_path(root, dest_rel);
            if (fs::exists(dest_path))
                throw CmintError(ErrorCode::Conflict,
                                 "Cannot eject: destination file already exists: " + dest_rel);
            auto content = strip_generated_header(
                read_text(file), "# GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.");
            content = replace_all(std::move(content), ".cmint/cmake/", "cmake/");
            writes.emplace(dest_rel, std::move(content));
        }
    }

    const auto root_cmake = checked_path(root, "CMakeLists.txt");
    if (fs::is_regular_file(root_cmake)) {
        auto content = strip_generated_header(
            read_text(root_cmake), "# GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.");
        content = replace_all(std::move(content), ".cmint/cmake/", "cmake/");
        writes.emplace("CMakeLists.txt", std::move(content));
    }

    for (const auto* preset_name : {"CMakePresets.json", "CMakeUserPresets.json"}) {
        const auto preset_path = checked_path(root, preset_name);
        if (!fs::is_regular_file(preset_path)) continue;
        auto doc = read_json(preset_path);
        if (doc.is_object() && doc.contains("vendor") && doc.at("vendor").is_object()) {
            doc["vendor"].erase("cmint/managed");
            if (doc["vendor"].empty()) doc.erase("vendor");
            writes.emplace(preset_name, json_text(doc));
        }
    }

    const auto vcpkg_path = checked_path(root, "vcpkg.json");
    if (fs::is_regular_file(vcpkg_path)) {
        auto doc = read_json(vcpkg_path);
        if (doc.is_object() && doc.contains("$comment") && doc.at("$comment").is_string() &&
            doc.at("$comment").get_ref<const std::string&>().starts_with("GENERATED BY cmint")) {
            doc.erase("$comment");
            writes.emplace("vcpkg.json", json_text(doc));
        }
    }

    for (const auto* vscode_file : {".vscode/settings.json", ".vscode/tasks.json",
                                    ".vscode/launch.json", ".vscode/extensions.json"}) {
        const auto path = checked_path(root, vscode_file);
        if (!fs::is_regular_file(path)) continue;
        const auto original = read_text(path);
        const auto cleaned = strip_generated_header(
            original, "// GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.");
        if (cleaned != original) writes.emplace(vscode_file, cleaned);
    }

    const auto gitignore_path = checked_path(root, ".gitignore");
    if (fs::is_regular_file(gitignore_path)) {
        const auto original = read_text(gitignore_path);
        std::string cleaned;
        std::size_t pos = 0;
        while (pos < original.size()) {
            const auto nl = original.find('\n', pos);
            const auto line = nl == std::string::npos ? original.substr(pos) : original.substr(pos, nl - pos + 1);
            auto trimmed = line;
            while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r')) trimmed.pop_back();
            if (trimmed != "/.cmint/local.json" && trimmed != "/.cmint/local-state.json" &&
                trimmed != "/.cmint/lock/") {
                cleaned += line;
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        if (cleaned != original) writes.emplace(".gitignore", std::move(cleaned));
    }

    for (const auto& [name, content] : writes) {
        record_changed_file(name);
        std::cout << (dry_run ? "[dry-run] " : "") << "write  " << name << '\n';
        (void)content;
    }
    record_changed_file(".cmint/");
    std::cout << (dry_run ? "[dry-run] " : "") << "remove .cmint/\n";
    if (dry_run) return;

    std::map<std::string, std::optional<std::string>> backups;
    for (const auto& [name, content] : writes) {
        const auto path = checked_path(root, name);
        backups[name] = fs::exists(path) ? std::optional(read_text(path)) : std::nullopt;
        (void)content;
    }
    std::vector<std::string> completed;
    auto rollback_writes = [&]() -> std::string {
        std::string failures;
        for (auto it = completed.rbegin(); it != completed.rend(); ++it) {
            try {
                const auto path = checked_path(root, *it);
                if (backups.at(*it)) atomic_write(path, *backups.at(*it));
                else fs::remove(path);
            } catch (const std::exception& rollback) {
                failures += "\nRollback failed for " + *it + ": " + rollback.what();
            }
        }
        return failures;
    };

    try {
        for (const auto& [name, content] : writes) {
            atomic_write(checked_path(root, name), content);
            completed.push_back(name);
        }
    } catch (const std::exception& error) {
        throw CmintError(ErrorCode::IoError,
                         "Eject failed: " + std::string(error.what()) + rollback_writes());
    }

    // Release lock handle inside .cmint/ before removing .cmint/, and roll back if removal fails.
    lock.reset();
    std::error_code ec;
    fs::remove_all(checked_path(root, ".cmint"), ec);
    if (ec) {
        const auto failures = rollback_writes();
        throw CmintError(ErrorCode::IoError,
                         "Cannot remove .cmint/: " + ec.message() + failures);
    }
    std::cout << "Project ejected: " << root.string()
              << "\nYour project is now a standalone CMake project. Run 'cmake --preset <preset>' to build.\n";
}
}
