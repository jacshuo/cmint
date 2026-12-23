#pragma once

#include "cmint/scaffold.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cmint::detail {

inline void require(bool condition, const std::string& message,
                    ErrorCode code = ErrorCode::ValidationError,
                    const std::string& hint = {}) {
    if (!condition) throw CmintError(code, message, hint);
}

inline std::string to_lower_copy(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

inline std::string upper_copy(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return text;
}

inline std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        if (!out.empty()) out += ',';
        out += item;
    }
    return out;
}

inline std::string join_json_csv(const Json& array) {
    std::string out;
    for (const auto& item : array) {
        if (!out.empty()) out += ',';
        out += item.get<std::string>();
    }
    return out;
}

inline bool is_unescaped_quote(std::string_view text, std::size_t index, bool backslash_escapes = true) {
    if (index >= text.size() || text[index] != '"') return false;
    if (!backslash_escapes) return true;
    std::size_t backslashes = 0;
    while (index > backslashes && text[index - 1 - backslashes] == '\\') {
        ++backslashes;
    }
    return (backslashes % 2) == 0;
}

inline std::vector<std::string> split_csv_quoted(const std::string& text, bool backslash_escapes_quote = true) {
    std::vector<std::string> out;
    std::string current;
    bool in_quotes = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '"' && is_unescaped_quote(text, i, backslash_escapes_quote)) {
            in_quotes = !in_quotes;
            current += ch;
        } else if (ch == ',' && !in_quotes) {
            auto part = trim(current);
            if (!part.empty()) out.push_back(std::move(part));
            current.clear();
        } else {
            current += ch;
        }
    }
    require(!in_quotes, "Unclosed double quote in comma-separated list: " + text);
    auto part = trim(current);
    if (!part.empty()) out.push_back(std::move(part));
    return out;
}

inline bool is_any_absolute_path(std::string_view path) {
    if (path.empty()) return false;
    if (path.front() == '/' || path.front() == '\\') return true;
    if (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) &&
        path[1] == ':' && (path[2] == '/' || path[2] == '\\')) {
        return true;
    }
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') {
        return true;
    }
    return false;
}

inline bool has_parent_traversal_or_unsafe_segments(std::string_view raw, bool allow_dot = false) {
    if (raw.empty() || is_any_absolute_path(raw)) return true;
    std::string normalized(raw);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    std::size_t start = 0;
    while (start <= normalized.size()) {
        const auto slash = normalized.find('/', start);
        const auto seg = normalized.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (seg == ".." || (!allow_dot && seg == ".") || seg.find(':') != std::string::npos ||
            (!seg.empty() && !(allow_dot && seg == ".") && (seg.back() == '.' || seg.back() == ' '))) {
            return true;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return false;
}

inline std::string normalize_clean_relative_path(std::string raw) {
    raw = trim(std::move(raw));
    std::replace(raw.begin(), raw.end(), '\\', '/');
    std::string collapsed;
    collapsed.reserve(raw.size());
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto slash = raw.find('/', start);
        const auto seg = raw.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!seg.empty() && seg != ".") {
            if (!collapsed.empty()) collapsed += '/';
            collapsed += seg;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (collapsed.empty() && !raw.empty()) return ".";
    return collapsed;
}

// Escape backslashes, double quotes, and $ so CMake quoted arguments treat text literally.
inline std::string escape_cmake_literal(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 4);
    for (char ch : value) {
        if (ch == '\\' || ch == '"' || ch == '$') out += '\\';
        out += ch;
    }
    return out;
}

// Escape a literal payload embedded inside $<...:payload> inside a CMake double-quoted string.
inline std::string escape_cmake_genex_payload(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        if (ch == '>') {
            out += "$<ANGLE-R>";
        } else if (ch == ';') {
            out += "$<SEMICOLON>";
        } else {
            if (ch == '\\' || ch == '"' || ch == '$') out += '\\';
            out += ch;
        }
    }
    return out;
}

inline std::string cmake_bracket_argument(const std::string& text) {
    std::string delimiter = "=";
    while ((text + "]").find("]" + delimiter + "]") != std::string::npos) {
        delimiter += '=';
    }
    return "[" + delimiter + "[\n" + text + "]" + delimiter + "]";
}

inline std::string normalize_platform_prefix(const std::string& token) {
    const auto lower = to_lower_copy(token);
    if (lower == "win" || lower == "windows") return "win";
    if (lower == "macos" || lower == "darwin") return "macos";
    if (lower == "linux") return "linux";
    if (lower == "unix") return "unix";
    return "";
}

inline std::string normalize_config_prefix(const std::string& token) {
    const auto lower = to_lower_copy(token);
    if (lower == "debug" || lower == "release" || lower == "relwithdebinfo" || lower == "minsizerel")
        return lower;
    return "";
}

inline std::string cmake_config_upper(const std::string& config_lower) {
    if (config_lower == "debug") return "DEBUG";
    if (config_lower == "release") return "RELEASE";
    if (config_lower == "relwithdebinfo") return "RELWITHDEBINFO";
    if (config_lower == "minsizerel") return "MINSIZEREL";
    return "";
}

inline std::string cmake_config_name(const std::string& config_lower) {
    if (config_lower == "debug") return "Debug";
    if (config_lower == "release") return "Release";
    if (config_lower == "relwithdebinfo") return "RelWithDebInfo";
    if (config_lower == "minsizerel") return "MinSizeRel";
    return "";
}

inline std::string strip_platform_and_config_prefixes(const std::string& raw) {
    std::string rest = trim(raw);
    for (int step = 0; step < 2; ++step) {
        const auto colon = rest.find(':');
        if (colon == std::string::npos || colon == 0) break;
        const auto tok = rest.substr(0, colon);
        if (!normalize_platform_prefix(tok).empty() || !normalize_config_prefix(tok).empty()) {
            rest = rest.substr(colon + 1);
            continue;
        }
        break;
    }
    return rest;
}

inline const std::set<std::string>& reserved_target_and_device_names() {
    static const std::set<std::string> names{
        "all", "clean", "help", "test", "install", "package",
        "edit_cache", "rebuild_cache", "build", "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    return names;
}

inline const std::set<std::string>& reserved_device_names() {
    static const std::set<std::string> names{
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    return names;
}

inline const std::set<std::string>& cpp_keywords() {
    static const std::set<std::string> keywords{
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break",
        "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept",
        "const", "consteval", "constexpr", "constinit", "const_cast", "continue", "co_await",
        "co_return", "co_yield", "decltype", "default", "delete", "do", "double", "dynamic_cast",
        "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto",
        "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
        "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "register",
        "reinterpret_cast", "requires", "return", "short", "signed", "sizeof", "static",
        "static_assert", "static_cast", "std", "struct", "switch", "template", "this",
        "thread_local", "throw", "true", "try", "typedef", "typeid", "typename", "union",
        "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq"
    };
    return keywords;
}

inline bool is_valid_namespace_segment(const std::string& seg) {
    if (seg.empty() || !(seg.front() >= 'a' && seg.front() <= 'z')) return false;
    if (seg.find("__") != std::string::npos) return false;
    for (char ch : seg) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return !cpp_keywords().contains(seg) && !reserved_target_and_device_names().contains(seg);
}

inline bool is_cmake_link_keyword(const std::string& token) {
    return token == "PRIVATE" || token == "PUBLIC" || token == "INTERFACE" ||
           token == "debug" || token == "optimized" || token == "general";
}

inline bool is_shared_library_filename(const std::string& raw_path) {
    const auto fname = to_lower_copy(fs::path(raw_path).filename().string());
    const auto ext = to_lower_copy(fs::path(raw_path).extension().string());
    if (ext == ".dll" || ext == ".dylib" || ext == ".so") return true;
    // Match versioned shared libraries such as libfoo.so.1 or libfoo.so.1.2.3
    const auto so_pos = fname.find(".so.");
    if (so_pos != std::string::npos && so_pos + 4 < fname.size()) {
        for (std::size_t i = so_pos + 4; i < fname.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(fname[i])) && fname[i] != '.') return false;
        }
        return true;
    }
    return false;
}

inline Json* find_target_mut(Json& config, const std::string& name) {
    if (!config.contains("targets")) return nullptr;
    for (auto& t : config["targets"])
        if (t.at("name") == name) return &t;
    return nullptr;
}

inline const Json* find_target(const Json& config, const std::string& name) {
    if (!config.contains("targets")) return nullptr;
    for (const auto& t : config.at("targets"))
        if (t.at("name") == name) return &t;
    return nullptr;
}

inline Json* find_kit_mut(Json& config, const std::string& name) {
    if (!config.contains("kits")) return nullptr;
    for (auto& k : config["kits"])
        if (k.at("name") == name) return &k;
    return nullptr;
}

inline const Json* find_kit(const Json& config, const std::string& name) {
    if (!config.contains("kits")) return nullptr;
    for (const auto& k : config.at("kits"))
        if (k.at("name") == name) return &k;
    return nullptr;
}

inline bool is_core_library(const Json& config, const Json& target) {
    if (target.at("kind") == "EXECUTABLE" || target.value("test", false)) return false;
    const auto root = target.value("root", std::string());
    const auto layout = config.value("layout", std::string());
    return root.empty() || (layout == "workspace" && root == "libraries/core");
}

inline std::string cmake_target_name(const Json& config, const Json& target) {
    const auto name = target.at("name").get<std::string>();
    if (target.at("kind") == "EXECUTABLE" || target.value("test", false)) return name;
    const auto ns = config.at("namespace").get<std::string>();
    if (name == ns || name.starts_with(ns + "_")) return name;
    return ns + "_" + name;
}

inline std::string cmake_target_name_by_logical(const Json& config, const std::string& logical_name) {
    if (const auto* t = find_target(config, logical_name)) return cmake_target_name(config, *t);
    return logical_name;
}

inline std::string default_link_target_name(const Json& config) {
    if (!config.contains("targets") || config.at("targets").empty())
        throw CmintError(ErrorCode::ValidationError, "Project has no targets to link dependency");
    for (const auto& t : config.at("targets")) {
        if (is_core_library(config, t)) return t.at("name").get<std::string>();
    }
    for (const auto& t : config.at("targets")) {
        if (!t.value("test", false) && t.at("kind") != "EXECUTABLE")
            return t.at("name").get<std::string>();
    }
    return config.at("targets").at(0).at("name").get<std::string>();
}

void atomic_write_file(const fs::path& path, const std::string& content);
fs::path normalize_root_path(const fs::path& input);
std::string random_hex_128();
bool is_redirect_path(const fs::path& path);

class ProjectLock {
    fs::path path_;
public:
    explicit ProjectLock(const fs::path& root);
    ~ProjectLock();
    ProjectLock(const ProjectLock&) = delete;
    ProjectLock& operator=(const ProjectLock&) = delete;
};

Files render_seed_docs(const Json& config);
bool is_tool_config_seed(std::string_view name);
bool is_legacy_tool_config_seed(std::string_view name, std::string_view existing);
bool is_legacy_gitignore_seed(std::string_view existing);
std::string normalize_newlines_lf(std::string_view text);

inline constexpr std::size_t kMaxHistoryEntries = 10;
inline constexpr std::uint64_t kMaxHistoryExternalBytes = 64ULL * 1024ULL * 1024ULL;

struct HistoryFileDelta {
    std::string path;
    std::optional<std::string> before_bytes;
    std::optional<std::string> after_bytes;
};

void set_history_invocation(std::string command, std::string summary);
std::pair<std::string, std::string> current_history_invocation();
bool is_history_suppressed() noexcept;
bool is_history_batch_active() noexcept;

class ScopedHistoryContext {
    std::string prev_command_;
    std::string prev_summary_;
public:
    ScopedHistoryContext(std::string command, std::string summary);
    ~ScopedHistoryContext();
    ScopedHistoryContext(const ScopedHistoryContext&) = delete;
    ScopedHistoryContext& operator=(const ScopedHistoryContext&) = delete;
};

class ScopedHistorySuppress {
    bool prev_;
public:
    ScopedHistorySuppress();
    ~ScopedHistorySuppress();
    ScopedHistorySuppress(const ScopedHistorySuppress&) = delete;
    ScopedHistorySuppress& operator=(const ScopedHistorySuppress&) = delete;
};

class ScopedHistoryBatch {
    fs::path root_;
    std::string command_;
    std::string summary_;
    bool active_{true};
    bool committed_{false};
    std::vector<HistoryFileDelta> deltas_;
    std::vector<std::string> skipped_external_;
public:
    ScopedHistoryBatch(fs::path root, std::string command, std::string summary);
    ~ScopedHistoryBatch();
    ScopedHistoryBatch(const ScopedHistoryBatch&) = delete;
    ScopedHistoryBatch& operator=(const ScopedHistoryBatch&) = delete;
    void add_delta(HistoryFileDelta delta);
    void add_deltas(const std::vector<HistoryFileDelta>& deltas);
    void add_skipped_external(const std::vector<std::string>& skipped);
    void commit();
};

void record_history_deltas_locked(const fs::path& root, const std::string& command,
                                  const std::string& summary,
                                  const std::vector<HistoryFileDelta>& deltas,
                                  const std::vector<std::string>& skipped_external = {});
void record_history_deltas(const fs::path& root, const std::string& command,
                           const std::string& summary,
                           const std::vector<HistoryFileDelta>& deltas,
                           const std::vector<std::string>& skipped_external = {});
void collect_tree_file_snapshots(const fs::path& root, const std::string& rel_dir,
                                 bool is_before, std::vector<HistoryFileDelta>& deltas,
                                 std::vector<std::string>& skipped_external);
std::optional<std::string> read_history_blob(const fs::path& root, const std::string& entry_id,
                                             const std::string& blob_rel);

fs::path current_executable_path();
std::string expand_user_path(const std::string& raw);
bool is_strict_semver(const std::string& v);
int compare_semver(const std::string& a, const std::string& b);
std::optional<std::string> query_latest_cmint_version();

} // namespace cmint::detail

namespace cmint::tui {

std::optional<std::string> suggest_closest_match(const std::vector<std::string>& items,
                                                 const std::string& query);

std::string tui_prompt(const std::string& label, const std::string& fallback,
                       const InputValidator& validate = {},
                       const std::string& description = "");
bool tui_confirm(const std::string& label, bool fallback,
                 const std::string& description = "", bool danger = false);
std::string tui_pick(const std::vector<std::string>& items, const std::string& title,
                     std::string query, const std::string& fallback,
                     bool multiple, const InputValidator& validate,
                     const std::map<std::string, std::string>& details,
                     const std::string& description = "");
void print_review_card(const std::string& title,
                       const std::vector<std::pair<std::string, std::string>>& rows);

struct BuildProgress {
    int current{};
    int total{};
    std::string label;
};

std::optional<BuildProgress> parse_build_progress_line(std::string_view line);

class ScopedSpinner {
    struct Impl;
    Impl* impl_{nullptr};
public:
    explicit ScopedSpinner(std::string message);
    ~ScopedSpinner();
    ScopedSpinner(const ScopedSpinner&) = delete;
    ScopedSpinner& operator=(const ScopedSpinner&) = delete;
    void update(std::string message);
    void succeed(const std::string& message = "");
    void warn(const std::string& message = "");
    void fail(const std::string& message = "");
};

int run_build_with_progress(const std::string& label,
                            const std::vector<std::string>& arguments,
                            const fs::path& cwd = {},
                            const std::map<std::string, std::string>& env_overrides = {});

enum class TreeNodeKind {
    Group,
    Target,
    Kit,
    Class,
    File,
    Test,
    Dependency,
    Vendor,
    Edge
};

struct TreeNode {
    std::string id;
    std::string parent_id;
    std::string label;
    std::string badge;
    std::string meta;
    TreeNodeKind kind{TreeNodeKind::Group};
    bool expanded{false};
    int depth{0};
    std::vector<std::string> child_ids;
    std::vector<std::pair<std::string, std::string>> inspector_fields;
    std::vector<std::string> uses;
    std::vector<std::string> used_by;
    std::vector<std::string> includes;
    std::vector<std::string> included_by;
    std::string focus_target;
    std::string focus_kit;
    std::string search_text;
};

struct TreeViewModel {
    std::string project_name;
    int cpp_standard{23};
    std::vector<TreeNode> nodes;
    std::map<std::string, std::size_t> index_by_id;
    std::vector<std::string> root_ids;

    TreeNode* find_mut(const std::string& id);
    const TreeNode* find(const std::string& id) const;
    void toggle_expand(const std::string& id);
    void set_all_expanded(bool expanded);
    std::vector<std::size_t> visible_indices(const std::string& filter,
                                             const std::string& focus_target = "",
                                             const std::string& focus_kit = "") const;
};

TreeViewModel build_tree_model(const fs::path& root, const Json& config, bool show_files);

void run_interactive_tree(const fs::path& root, const Json& config, bool show_files,
                          const std::string& initial_focus_target,
                          const std::string& initial_focus_kit,
                          const std::string& default_dump_name,
                          const std::function<std::string()>& static_diagram_fn);

std::vector<std::string> compute_compact_diff(const std::optional<std::string>& before_bytes,
                                              const std::optional<std::string>& after_bytes,
                                              std::size_t max_lines = 40);
void run_interactive_history(const fs::path& root);

} // namespace cmint::tui
