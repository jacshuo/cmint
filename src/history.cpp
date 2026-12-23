#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace cmint {
namespace {

constexpr const char* kHistoryIndex = ".cmint/history/index.json";
constexpr const char* kHistoryEntriesDir = ".cmint/history/entries";

thread_local std::string g_history_command;
thread_local std::string g_history_summary;
thread_local bool g_history_suppressed = false;
thread_local std::vector<detail::ScopedHistoryBatch*> g_batch_stack;

bool is_ignored_history_path(std::string_view path) {
    return path == ".cmint/history" || path.starts_with(".cmint/history/") ||
           path == ".cmint/lock" || path.starts_with(".cmint/lock/");
}

std::string fnv1a_hex_64(std::string_view data) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : data) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << hash;
    return out.str();
}

std::string iso_timestamp_now() {
    const std::time_t now = std::time(nullptr);
    std::tm local_tm{};
    std::tm utc_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &now);
    gmtime_s(&utc_tm, &now);
#else
    localtime_r(&now, &local_tm);
    gmtime_r(&now, &utc_tm);
#endif
    // Compute offset in minutes without platform-specific tm_gmtoff.
    const auto local_days = std::mktime(&local_tm);
    const auto utc_as_local = std::mktime(&utc_tm);
    long offset_sec = static_cast<long>(std::difftime(local_days, utc_as_local));
    if (local_tm.tm_isdst > 0 && utc_tm.tm_isdst == 0) {
        // difftime handles DST differently across libc implementations; rely on struct fields cleanly.
        const long hour_diff = static_cast<long>(local_tm.tm_hour) - static_cast<long>(utc_tm.tm_hour);
        const long min_diff = static_cast<long>(local_tm.tm_min) - static_cast<long>(utc_tm.tm_min);
        long day_diff = static_cast<long>(local_tm.tm_yday) - static_cast<long>(utc_tm.tm_yday);
        if (day_diff > 1) day_diff = -1;
        else if (day_diff < -1) day_diff = 1;
        offset_sec = day_diff * 86400L + hour_diff * 3600L + min_diff * 60L;
    }
    std::ostringstream out;
    out << std::put_time(&local_tm, "%Y-%m-%dT%H:%M:%S");
    if (offset_sec == 0) {
        out << 'Z';
    } else {
        const char sign = offset_sec >= 0 ? '+' : '-';
        const long abs_sec = offset_sec >= 0 ? offset_sec : -offset_sec;
        const long oh = abs_sec / 3600L;
        const long om = (abs_sec % 3600L) / 60L;
        out << sign << std::setw(2) << std::setfill('0') << oh << ':'
            << std::setw(2) << std::setfill('0') << om;
    }
    return out.str();
}

std::string make_entry_id(std::uint64_t seq) {
    const auto rnd = detail::random_hex_128();
    std::ostringstream out;
    out << std::setw(6) << std::setfill('0') << seq << '-' << rnd.substr(0, 8);
    return out.str();
}

std::optional<std::string> read_optional_regular_file(const fs::path& path) {
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) return std::nullopt;
    if (!fs::is_regular_file(st)) return std::nullopt;
    return read_text(path);
}

std::vector<detail::HistoryFileDelta> merge_deltas(const std::vector<detail::HistoryFileDelta>& input) {
    std::map<std::string, detail::HistoryFileDelta> by_path;
    for (const auto& d : input) {
        if (d.path.empty() || is_ignored_history_path(d.path)) continue;
        auto it = by_path.find(d.path);
        if (it == by_path.end()) {
            by_path.emplace(d.path, d);
        } else {
            // Preserve earliest before_bytes, update to latest after_bytes.
            it->second.after_bytes = d.after_bytes;
        }
    }
    std::vector<detail::HistoryFileDelta> out;
    out.reserve(by_path.size());
    for (auto& [_, d] : by_path) {
        if (d.before_bytes == d.after_bytes) continue;
        out.push_back(std::move(d));
    }
    return out;
}

bool is_safe_entry_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (char ch : id) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok) return false;
    }
    return true;
}

Json load_raw_index(const fs::path& root) {
    const auto idx_path = project_path(root, kHistoryIndex);
    std::error_code ec;
    if (!fs::is_regular_file(idx_path, ec) || ec) {
        return Json{
            {"schema", 1},
            {"nextSeq", 1},
            {"cursor", 0},
            {"entries", Json::array()}
        };
    }
    auto data = read_json(idx_path);
    if (!data.is_object() || data.value("schema", 0) != 1 ||
        !data.contains("entries") || !data.at("entries").is_array()) {
        throw CmintError(ErrorCode::ValidationError,
                         "Corrupted history index at " + std::string(kHistoryIndex) +
                             ". Remove .cmint/history/ to reset local history.");
    }
    const auto count = data.at("entries").size();
    const auto raw_cursor = data.value("cursor", static_cast<std::size_t>(0));
    data["cursor"] = std::min(raw_cursor, count);
    if (!data.contains("nextSeq") || !data.at("nextSeq").is_number_unsigned()) {
        std::uint64_t max_seq = 0;
        for (const auto& e : data.at("entries")) {
            max_seq = std::max(max_seq, e.value("seq", std::uint64_t{0}));
        }
        data["nextSeq"] = max_seq + 1;
    }
    return data;
}

void cleanup_orphan_entry_dirs(const fs::path& root, const Json& index) {
    const auto entries_root = project_path(root, kHistoryEntriesDir);
    std::error_code ec;
    if (!fs::is_directory(entries_root, ec) || ec) return;
    std::set<std::string> keep;
    for (const auto& e : index.at("entries")) {
        const auto id = e.value("id", std::string());
        if (is_safe_entry_id(id)) keep.insert(id);
    }
    for (const auto& ent : fs::directory_iterator(entries_root, ec)) {
        if (ec) break;
        const auto name = ent.path().filename().string();
        if (!keep.contains(name)) {
            std::error_code rm_ec;
            fs::remove_all(ent.path(), rm_ec);
        }
    }
}

void save_raw_index(const fs::path& root, const Json& index) {
    const auto idx_path = project_path(root, kHistoryIndex);
    detail::atomic_write_file(idx_path, json_text(index));
    cleanup_orphan_entry_dirs(root, index);
}

void remove_entry_dir(const fs::path& root, const std::string& id) {
    if (!is_safe_entry_id(id)) return;
    std::error_code ec;
    const auto dir = project_path(root, std::string(kHistoryEntriesDir) + "/" + id);
    if (fs::exists(dir, ec)) fs::remove_all(dir, ec);
}

HistoryEntry parse_entry_json(const Json& ej) {
    HistoryEntry entry;
    entry.id = ej.at("id").get<std::string>();
    entry.seq = ej.at("seq").get<std::uint64_t>();
    entry.timestamp = ej.value("timestamp", std::string());
    entry.command = ej.value("command", std::string("cmint"));
    entry.summary = ej.value("summary", entry.command);
    if (ej.contains("skippedExternal") && ej.at("skippedExternal").is_array()) {
        for (const auto& s : ej.at("skippedExternal")) {
            entry.skipped_external.push_back(s.get<std::string>());
        }
    }
    if (ej.contains("files") && ej.at("files").is_array()) {
        for (const auto& fj : ej.at("files")) {
            HistoryFileRecord rec;
            rec.path = fj.at("path").get<std::string>();
            rec.kind = fj.value("kind", std::string("modified"));
            rec.before_exists = fj.value("beforeExists", false);
            rec.after_exists = fj.value("afterExists", false);
            rec.before_hash = fj.value("beforeHash", std::string());
            rec.after_hash = fj.value("afterHash", std::string());
            rec.before_size = fj.value("beforeSize", std::uint64_t{0});
            rec.after_size = fj.value("afterSize", std::uint64_t{0});
            rec.before_blob = fj.value("beforeBlob", std::string());
            rec.after_blob = fj.value("afterBlob", std::string());
            entry.files.push_back(std::move(rec));
        }
    }
    return entry;
}

bool file_matches_expected(const fs::path& root, const HistoryFileRecord& rec, bool expect_after) {
    const auto path = project_path(root, rec.path);
    const bool expected_exists = expect_after ? rec.after_exists : rec.before_exists;
    const auto& expected_hash = expect_after ? rec.after_hash : rec.before_hash;
    const auto expected_size = expect_after ? rec.after_size : rec.before_size;

    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) {
        return !expected_exists;
    }
    if (!fs::is_regular_file(st)) return false;
    if (!expected_exists) return false;
    const auto live_bytes = read_text(path);
    if (static_cast<std::uint64_t>(live_bytes.size()) != expected_size) return false;
    return fnv1a_hex_64(live_bytes) == expected_hash;
}

Json entry_stats_json(const HistoryEntry& entry) {
    int added = 0, modified = 0, removed = 0;
    for (const auto& f : entry.files) {
        if (f.kind == "added") ++added;
        else if (f.kind == "removed") ++removed;
        else ++modified;
    }
    return Json{{"added", added}, {"modified", modified}, {"removed", removed},
                {"total", static_cast<int>(entry.files.size())}};
}

Json entry_to_json(const HistoryEntry& entry, const std::string& status, bool is_next_undo, bool is_next_redo) {
    Json files_arr = Json::array();
    bool any_dirty = false;
    for (const auto& f : entry.files) {
        if (f.dirty) any_dirty = true;
        files_arr.push_back({
            {"path", f.path},
            {"kind", f.kind},
            {"beforeExists", f.before_exists},
            {"afterExists", f.after_exists},
            {"beforeSize", f.before_size},
            {"afterSize", f.after_size},
            {"dirty", f.dirty}
        });
    }
    Json out{
        {"id", entry.id},
        {"seq", entry.seq},
        {"timestamp", entry.timestamp},
        {"command", entry.command},
        {"summary", entry.summary},
        {"status", status},
        {"nextUndo", is_next_undo},
        {"nextRedo", is_next_redo},
        {"dirty", any_dirty},
        {"stats", entry_stats_json(entry)},
        {"files", files_arr}
    };
    if (!entry.skipped_external.empty()) {
        out["skippedExternal"] = entry.skipped_external;
    }
    return out;
}

Json timeline_to_json(const HistoryTimeline& tl) {
    Json entries_arr = Json::array();
    for (std::size_t i = 0; i < tl.entries.size(); ++i) {
        const bool applied = i < tl.cursor;
        const bool next_undo = tl.cursor > 0 && i == tl.cursor - 1;
        const bool next_redo = tl.cursor < tl.entries.size() && i == tl.cursor;
        entries_arr.push_back(entry_to_json(tl.entries[i], applied ? "applied" : "undone", next_undo, next_redo));
    }
    return Json{
        {"project", tl.project_name},
        {"root", tl.root.generic_string()},
        {"maxEntries", tl.max_entries},
        {"cursor", tl.cursor},
        {"undoAvailable", tl.cursor},
        {"redoAvailable", tl.entries.size() - tl.cursor},
        {"entries", entries_arr}
    };
}

void print_plain_timeline(const HistoryTimeline& tl) {
    const std::size_t undo_avail = tl.cursor;
    const std::size_t redo_avail = tl.entries.size() - tl.cursor;
    std::cout << "History for " << tl.project_name
              << " (" << tl.entries.size() << '/' << tl.max_entries
              << " slots | undo: " << undo_avail
              << " | redo: " << redo_avail << ")\n";
    if (tl.entries.empty()) {
        std::cout << "  No recorded operations yet.\n";
        return;
    }
    auto print_head = [&] {
        std::cout << "  --- HEAD (current workspace) ---\n";
    };
    bool head_printed = false;
    for (std::size_t rev = tl.entries.size(); rev-- > 0;) {
        if (!head_printed && rev + 1 == tl.cursor) {
            print_head();
            head_printed = true;
        }
        const auto& e = tl.entries[rev];
        const bool applied = rev < tl.cursor;
        const bool next_undo = tl.cursor > 0 && rev == tl.cursor - 1;
        const bool next_redo = tl.cursor < tl.entries.size() && rev == tl.cursor;
        std::string badge = next_undo ? "[NEXT UNDO]"
                          : next_redo ? "[NEXT REDO]"
                          : applied   ? "[APPLIED]  "
                                      : "[UNDONE]   ";
        int added = 0, modified = 0, removed = 0;
        bool any_dirty = false;
        for (const auto& f : e.files) {
            if (f.kind == "added") ++added;
            else if (f.kind == "removed") ++removed;
            else ++modified;
            if (f.dirty) any_dirty = true;
        }
        std::cout << "  " << badge << " #" << e.seq << "  " << e.timestamp
                  << "  " << e.command
                  << "  (+" << added << " ~" << modified << " -" << removed << ")"
                  << (any_dirty ? " [DIRTY]" : "") << '\n';
        if (!e.summary.empty() && e.summary != e.command) {
            std::cout << "      " << e.summary << '\n';
        }
        for (const auto& f : e.files) {
            if (f.path.starts_with(".cmint/")) continue;
            const char sym = f.kind == "added" ? '+' : (f.kind == "removed" ? '-' : '~');
            std::cout << "        " << sym << ' ' << f.path
                      << (f.dirty ? " [DIRTY]" : "") << '\n';
        }
    }
    if (!head_printed) print_head();
}

void write_history_entry_locked(const fs::path& root, const std::string& command,
                                const std::string& summary,
                                const std::vector<detail::HistoryFileDelta>& raw_deltas,
                                const std::vector<std::string>& skipped_external) {
    const auto deltas = merge_deltas(raw_deltas);
    if (deltas.empty()) return;

    auto index = load_raw_index(root);
    auto& entries = index["entries"];
    const std::size_t cursor = std::min(index.value("cursor", static_cast<std::size_t>(0)), entries.size());

    // Branching: discard undone redo entries when a new operation commits.
    for (std::size_t i = cursor; i < entries.size(); ++i) {
        remove_entry_dir(root, entries.at(i).value("id", std::string()));
    }
    while (entries.size() > cursor) {
        entries.erase(entries.end() - 1);
    }

    const std::uint64_t seq = index.value("nextSeq", std::uint64_t{1});
    index["nextSeq"] = seq + 1;
    const std::string entry_id = make_entry_id(seq);
    const std::string entry_rel = std::string(kHistoryEntriesDir) + "/" + entry_id;

    Json files_json = Json::array();
    std::size_t blob_idx = 0;
    try {
        for (const auto& d : deltas) {
            const bool before_exists = d.before_bytes.has_value();
            const bool after_exists = d.after_bytes.has_value();
            const std::string kind = (!before_exists && after_exists) ? "added"
                                   : (before_exists && !after_exists) ? "removed"
                                                                      : "modified";
            Json fj{
                {"path", d.path},
                {"kind", kind},
                {"beforeExists", before_exists},
                {"afterExists", after_exists},
                {"beforeSize", before_exists ? static_cast<std::uint64_t>(d.before_bytes->size()) : std::uint64_t{0}},
                {"afterSize", after_exists ? static_cast<std::uint64_t>(d.after_bytes->size()) : std::uint64_t{0}},
                {"beforeHash", before_exists ? fnv1a_hex_64(*d.before_bytes) : std::string()},
                {"afterHash", after_exists ? fnv1a_hex_64(*d.after_bytes) : std::string()},
                {"beforeBlob", std::string()},
                {"afterBlob", std::string()}
            };
            const std::string idx_name = std::to_string(blob_idx++) + ".bin";
            if (before_exists) {
                const std::string blob_rel = "before/" + idx_name;
                detail::atomic_write_file(project_path(root, entry_rel + "/" + blob_rel), *d.before_bytes);
                fj["beforeBlob"] = blob_rel;
            }
            if (after_exists) {
                const std::string blob_rel = "after/" + idx_name;
                detail::atomic_write_file(project_path(root, entry_rel + "/" + blob_rel), *d.after_bytes);
                fj["afterBlob"] = blob_rel;
            }
            files_json.push_back(std::move(fj));
        }

        Json entry_json{
            {"id", entry_id},
            {"seq", seq},
            {"timestamp", iso_timestamp_now()},
            {"command", command.empty() ? std::string("cmint") : command},
            {"summary", summary.empty() ? (command.empty() ? std::string("cmint") : command) : summary},
            {"files", std::move(files_json)}
        };
        if (!skipped_external.empty()) {
            entry_json["skippedExternal"] = skipped_external;
        }
        entries.push_back(std::move(entry_json));

        while (entries.size() > detail::kMaxHistoryEntries) {
            remove_entry_dir(root, entries.front().value("id", std::string()));
            entries.erase(entries.begin());
        }
        index["cursor"] = entries.size();
        save_raw_index(root, index);
    } catch (...) {
        remove_entry_dir(root, entry_id);
        throw;
    }
}

void apply_history_steps(const fs::path& destination, bool is_undo, int steps, bool force, bool dry_run) {
    if (steps < 1 || steps > static_cast<int>(detail::kMaxHistoryEntries)) {
        throw CmintError(ErrorCode::ValidationError,
                         "Steps must be between 1 and " + std::to_string(detail::kMaxHistoryEntries));
    }
    const auto root = resolve_project_root(destination);
    if (!fs::is_regular_file(project_path(root, ".cmint/state.json"))) {
        throw CmintError(ErrorCode::NotFound, "Not a managed cmint project: " + root.string());
    }

    const std::string verb = is_undo ? "undo" : "redo";
    const std::string past_verb = is_undo ? "undone" : "redone";

    std::optional<detail::ProjectLock> lock;
    if (!dry_run) {
        project_path(root, ".cmint/lock");
        lock.emplace(root);
    }

    auto index = load_raw_index(root);
    const auto& entries_json = index.at("entries");
    const std::size_t total = entries_json.size();
    const std::size_t cursor = std::min(index.value("cursor", static_cast<std::size_t>(0)), total);
    const std::size_t available = is_undo ? cursor : (total - cursor);

    if (available < static_cast<std::size_t>(steps)) {
        if (available == 0) {
            throw CmintError(ErrorCode::NotFound,
                             is_undo ? "Nothing to undo." : "Nothing to redo.",
                             "Inspect available operations with 'cmint undo --list'.");
        }
        throw CmintError(ErrorCode::NotFound,
                         "Cannot " + verb + " " + std::to_string(steps) + " step(s); only " +
                             std::to_string(available) + " available.",
                         "Inspect available operations with 'cmint undo --list'.");
    }

    // Collect the exact sequence of entries to apply in execution order.
    std::vector<HistoryEntry> batch_entries;
    batch_entries.reserve(static_cast<std::size_t>(steps));
    for (int i = 0; i < steps; ++i) {
        const std::size_t idx = is_undo
            ? (cursor - 1 - static_cast<std::size_t>(i))
            : (cursor + static_cast<std::size_t>(i));
        batch_entries.push_back(parse_entry_json(entries_json.at(idx)));
    }

    // Preflight all steps cleanly before mutating disk.
    std::map<std::string, std::optional<std::string>> virtual_live;
    std::vector<std::string> dirty_files;
    std::set<std::string> dirty_seen;
    struct PlannedFileOp {
        std::string path;
        std::optional<std::string> target;
    };
    std::vector<PlannedFileOp> all_ops;
    std::map<std::string, std::optional<std::string>> final_targets;

    for (const auto& entry : batch_entries) {
        for (const auto& f : entry.files) {
            (void)project_path(root, f.path); // symlink/traversal check
            const bool expect_after = is_undo;
            const bool expected_exists = expect_after ? f.after_exists : f.before_exists;
            const auto& expected_hash = expect_after ? f.after_hash : f.before_hash;
            const auto expected_size = expect_after ? f.after_size : f.before_size;

            const bool target_exists = is_undo ? f.before_exists : f.after_exists;
            const auto& target_blob = is_undo ? f.before_blob : f.after_blob;

            std::optional<std::string> target_bytes;
            if (target_exists) {
                target_bytes = detail::read_history_blob(root, entry.id, target_blob);
                if (!target_bytes) {
                    throw CmintError(ErrorCode::IoError,
                                     "History snapshot blob missing for " + f.path + " (entry #" +
                                         std::to_string(entry.seq) + ").");
                }
            }

            if (!force) {
                bool matches = false;
                auto vit = virtual_live.find(f.path);
                if (vit != virtual_live.end()) {
                    if (!expected_exists) matches = !vit->second.has_value();
                    else if (vit->second.has_value()) {
                        matches = static_cast<std::uint64_t>(vit->second->size()) == expected_size &&
                                  fnv1a_hex_64(*vit->second) == expected_hash;
                    }
                } else {
                    matches = file_matches_expected(root, f, expect_after);
                }
                if (!matches && dirty_seen.insert(f.path).second) {
                    dirty_files.push_back(f.path);
                }
            }
            virtual_live[f.path] = target_bytes;
            final_targets[f.path] = std::move(target_bytes);
        }
    }

    if (!dirty_files.empty() && !force) {
        std::string list;
        const std::size_t shown = std::min<std::size_t>(dirty_files.size(), 8);
        for (std::size_t i = 0; i < shown; ++i) {
            if (i) list += ", ";
            list += dirty_files[i];
        }
        if (dirty_files.size() > shown) {
            list += " (+" + std::to_string(dirty_files.size() - shown) + " more)";
        }
        const auto& first = batch_entries.front();
        throw CmintError(ErrorCode::Conflict,
                         "Cannot " + verb + " '" + first.command + "' (#" + std::to_string(first.seq) +
                             "): local changes detected in " + list + ".",
                         "Re-run with 'cmint " + verb + " --force' to overwrite local edits and restore the recorded snapshot.");
    }

    // Order mutations safely (matching save_project):
    // 1. Removals first (handles case-only renames on case-insensitive FS)
    // 2. Non-state writes next
    // 3. .cmint/local-state.json and .cmint/state.json LAST
    auto is_state_db = [](const std::string& name) {
        return name == ".cmint/state.json" || name == ".cmint/local-state.json";
    };
    std::vector<std::string> commit_order;
    commit_order.reserve(final_targets.size());
    for (const auto& [path, content] : final_targets)
        if (!content.has_value() && !is_state_db(path)) commit_order.push_back(path);
    for (const auto& [path, content] : final_targets)
        if (content.has_value() && !is_state_db(path)) commit_order.push_back(path);
    for (const auto& [path, content] : final_targets)
        if (is_state_db(path)) commit_order.push_back(path);

    for (const auto& path : commit_order) {
        const bool is_write = final_targets.at(path).has_value();
        record_changed_file(path);
        std::cout << (dry_run ? "[dry-run] " : "") << (is_write ? "write  " : "remove ") << path << '\n';
    }

    const std::size_t new_cursor = is_undo
        ? (cursor - static_cast<std::size_t>(steps))
        : (cursor + static_cast<std::size_t>(steps));

    Json applied_arr = Json::array();
    for (const auto& e : batch_entries) {
        applied_arr.push_back({
            {"id", e.id},
            {"seq", e.seq},
            {"command", e.command},
            {"summary", e.summary},
            {"timestamp", e.timestamp},
            {"stats", entry_stats_json(e)}
        });
    }
    record_json_extra(is_undo ? "undone" : "redone", applied_arr);
    record_json_extra("cursor", new_cursor);
    record_json_extra("undoAvailable", new_cursor);
    record_json_extra("redoAvailable", total - new_cursor);
    record_json_extra("forced", force);

    if (dry_run) return;

    std::set<std::string> removed_lower;
    for (const auto& [path, content] : final_targets) {
        if (!content.has_value()) removed_lower.insert(detail::to_lower_copy(path));
    }

    std::map<std::string, std::optional<std::string>> backups;
    for (const auto& rel : commit_order) {
        const auto abs = project_path(root, rel);
        bool exact_exists = fs::exists(abs);
        if (exact_exists && final_targets.at(rel).has_value() &&
            removed_lower.contains(detail::to_lower_copy(rel))) {
            exact_exists = false;
            std::error_code dir_ec;
            for (const auto& entry : fs::directory_iterator(abs.parent_path(), dir_ec)) {
                if (entry.path().filename() == abs.filename()) {
                    exact_exists = true;
                    break;
                }
            }
        }
        backups[rel] = exact_exists ? read_optional_regular_file(abs) : std::nullopt;
    }

    const auto cmint_root = root / ".cmint";
    auto prune_empty_parents = [&](fs::path parent) {
        std::error_code ec;
        while (!parent.empty() && parent != root && parent != cmint_root &&
               fs::is_directory(parent, ec) && !ec && fs::is_empty(parent, ec) && !ec) {
            if (!fs::remove(parent, ec) || ec) break;
            parent = parent.parent_path();
        }
    };

    std::vector<std::string> completed;
    try {
        for (const auto& rel : commit_order) {
            const auto& content = final_targets.at(rel);
            const auto abs = project_path(root, rel);
            if (content.has_value()) {
                detail::atomic_write_file(abs, *content);
            } else {
                std::error_code ec;
                if (fs::exists(fs::symlink_status(abs, ec))) fs::remove(abs);
            }
            completed.push_back(rel);
        }
    } catch (const std::exception& error) {
        std::string failures;
        for (auto it = completed.rbegin(); it != completed.rend(); ++it) {
            try {
                const auto abs = project_path(root, *it);
                if (backups.at(*it).has_value()) {
                    detail::atomic_write_file(abs, *backups.at(*it));
                } else {
                    std::error_code ec;
                    if (fs::exists(fs::symlink_status(abs, ec))) fs::remove(abs);
                    prune_empty_parents(abs.parent_path());
                }
            } catch (const std::exception& rollback) {
                failures += "\nRollback failed for " + *it + ": " + rollback.what();
            }
        }
        throw CmintError(ErrorCode::IoError,
                         "Failed to " + verb + ": " + std::string(error.what()) + failures);
    }

    for (const auto& rel : commit_order) {
        if (!final_targets.at(rel).has_value()) {
            prune_empty_parents(project_path(root, rel).parent_path());
        }
    }

    index["cursor"] = new_cursor;
    save_raw_index(root, index);

    if (steps == 1) {
        const auto& e = batch_entries.front();
        std::cout << (is_undo ? "Undid" : "Redid") << " #" << e.seq << " (" << e.command << ") — "
                  << commit_order.size() << " file(s) " << past_verb
                  << " [undo: " << new_cursor << ", redo: " << (total - new_cursor) << "].\n";
    } else {
        std::cout << (is_undo ? "Undid " : "Redid ") << steps << " operation(s) — "
                  << commit_order.size() << " file(s) updated"
                  << " [undo: " << new_cursor << ", redo: " << (total - new_cursor) << "].\n";
    }
    if (force && !dirty_files.empty()) {
        const std::string msg = "Forced overwrite of local changes in " + std::to_string(dirty_files.size()) + " file(s).";
        record_warning(msg);
        if (!is_json_mode()) std::cerr << "Warning: " << msg << '\n';
    }
}

} // namespace

namespace detail {

void set_history_invocation(std::string command, std::string summary) {
    g_history_command = std::move(command);
    g_history_summary = std::move(summary);
}

std::pair<std::string, std::string> current_history_invocation() {
    return {g_history_command, g_history_summary};
}

bool is_history_suppressed() noexcept {
    return g_history_suppressed;
}

bool is_history_batch_active() noexcept {
    return !g_batch_stack.empty();
}

ScopedHistoryContext::ScopedHistoryContext(std::string command, std::string summary)
    : prev_command_(std::move(g_history_command)),
      prev_summary_(std::move(g_history_summary)) {
    g_history_command = std::move(command);
    g_history_summary = std::move(summary);
}

ScopedHistoryContext::~ScopedHistoryContext() {
    g_history_command = std::move(prev_command_);
    g_history_summary = std::move(prev_summary_);
}

ScopedHistorySuppress::ScopedHistorySuppress() : prev_(g_history_suppressed) {
    g_history_suppressed = true;
}

ScopedHistorySuppress::~ScopedHistorySuppress() {
    g_history_suppressed = prev_;
}

ScopedHistoryBatch::ScopedHistoryBatch(fs::path root, std::string command, std::string summary)
    : root_(std::move(root)),
      command_(std::move(command)),
      summary_(std::move(summary)),
      active_(true),
      committed_(false) {
    g_batch_stack.push_back(this);
}

ScopedHistoryBatch::~ScopedHistoryBatch() {
    if (active_ && !g_batch_stack.empty() && g_batch_stack.back() == this) {
        g_batch_stack.pop_back();
    }
}

void ScopedHistoryBatch::add_delta(HistoryFileDelta delta) {
    deltas_.push_back(std::move(delta));
}

void ScopedHistoryBatch::add_deltas(const std::vector<HistoryFileDelta>& deltas) {
    deltas_.insert(deltas_.end(), deltas.begin(), deltas.end());
}

void ScopedHistoryBatch::add_skipped_external(const std::vector<std::string>& skipped) {
    skipped_external_.insert(skipped_external_.end(), skipped.begin(), skipped.end());
}

void ScopedHistoryBatch::commit() {
    if (!active_ || committed_) return;
    committed_ = true;
    active_ = false;
    if (!g_batch_stack.empty() && g_batch_stack.back() == this) {
        g_batch_stack.pop_back();
    }
    const auto merged = merge_deltas(deltas_);
    if (merged.empty()) return;
    const std::string cmd = command_.empty() ? g_history_command : command_;
    const std::string sum = summary_.empty() ? g_history_summary : summary_;
    record_history_deltas(root_, cmd, sum, merged, skipped_external_);
}

void record_history_deltas_locked(const fs::path& root, const std::string& command,
                                  const std::string& summary,
                                  const std::vector<HistoryFileDelta>& deltas,
                                  const std::vector<std::string>& skipped_external) {
    if (g_history_suppressed || deltas.empty()) return;
    if (!g_batch_stack.empty()) {
        g_batch_stack.back()->add_deltas(deltas);
        if (!skipped_external.empty()) g_batch_stack.back()->add_skipped_external(skipped_external);
        return;
    }
    const std::string cmd = command.empty() ? (g_history_command.empty() ? "cmint" : g_history_command) : command;
    const std::string sum = summary.empty() ? (g_history_summary.empty() ? cmd : g_history_summary) : summary;
    write_history_entry_locked(root, cmd, sum, deltas, skipped_external);
}

void record_history_deltas(const fs::path& root, const std::string& command,
                           const std::string& summary,
                           const std::vector<HistoryFileDelta>& deltas,
                           const std::vector<std::string>& skipped_external) {
    if (g_history_suppressed || deltas.empty()) return;
    if (!g_batch_stack.empty()) {
        g_batch_stack.back()->add_deltas(deltas);
        if (!skipped_external.empty()) g_batch_stack.back()->add_skipped_external(skipped_external);
        return;
    }
    const auto resolved = resolve_project_root(root);
    project_path(resolved, ".cmint/lock");
    ProjectLock lock(resolved);
    const std::string cmd = command.empty() ? (g_history_command.empty() ? "cmint" : g_history_command) : command;
    const std::string sum = summary.empty() ? (g_history_summary.empty() ? cmd : g_history_summary) : summary;
    write_history_entry_locked(resolved, cmd, sum, deltas, skipped_external);
}

void collect_tree_file_snapshots(const fs::path& root, const std::string& rel_dir,
                                 bool is_before, std::vector<HistoryFileDelta>& deltas,
                                 std::vector<std::string>& skipped_external) {
    const auto base = project_path(root, rel_dir);
    std::error_code ec;
    if (!fs::is_directory(base, ec) || ec) return;
    std::uint64_t total_bytes = 0;
    std::vector<std::pair<std::string, std::string>> files;
    for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
        const auto st = fs::symlink_status(it->path(), ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
        const auto sz = static_cast<std::uint64_t>(fs::file_size(it->path(), ec));
        if (ec) continue;
        if (total_bytes + sz > kMaxHistoryExternalBytes) {
            skipped_external.push_back(it->path().lexically_relative(root).generic_string());
            continue;
        }
        total_bytes += sz;
        const auto rel = it->path().lexically_relative(root).generic_string();
        files.emplace_back(rel, read_text(it->path()));
    }
    for (auto& [rel, content] : files) {
        HistoryFileDelta d;
        d.path = std::move(rel);
        if (is_before) d.before_bytes = std::move(content);
        else d.after_bytes = std::move(content);
        deltas.push_back(std::move(d));
    }
}

std::optional<std::string> read_history_blob(const fs::path& root, const std::string& entry_id,
                                             const std::string& blob_rel) {
    if (!is_safe_entry_id(entry_id) || blob_rel.empty()) return std::nullopt;
    const auto full_rel = std::string(kHistoryEntriesDir) + "/" + entry_id + "/" + blob_rel;
    const auto path = project_path(root, full_rel);
    return read_optional_regular_file(path);
}

} // namespace detail

HistoryTimeline load_history_timeline(const fs::path& destination, bool check_dirty) {
    const auto root = resolve_project_root(destination);
    if (!fs::is_regular_file(project_path(root, ".cmint/state.json"))) {
        throw CmintError(ErrorCode::NotFound, "Not a managed cmint project: " + root.string());
    }
    HistoryTimeline tl;
    tl.root = root;
    tl.max_entries = detail::kMaxHistoryEntries;
    try {
        const auto cfg = project_config(root);
        tl.project_name = cfg.value("name", root.filename().string());
    } catch (...) {
        tl.project_name = root.filename().string();
    }

    const auto index = load_raw_index(root);
    const auto& entries_json = index.at("entries");
    tl.cursor = std::min(index.value("cursor", static_cast<std::size_t>(0)), entries_json.size());
    tl.entries.reserve(entries_json.size());
    for (const auto& ej : entries_json) {
        tl.entries.push_back(parse_entry_json(ej));
    }

    if (check_dirty) {
        // Compute live dirty status for the immediate undo and redo targets.
        if (tl.cursor > 0) {
            auto& next_undo = tl.entries[tl.cursor - 1];
            for (auto& f : next_undo.files) {
                f.dirty = !file_matches_expected(root, f, /*expect_after=*/true);
            }
        }
        if (tl.cursor < tl.entries.size()) {
            auto& next_redo = tl.entries[tl.cursor];
            for (auto& f : next_redo.files) {
                f.dirty = !file_matches_expected(root, f, /*expect_after=*/false);
            }
        }
    }
    return tl;
}

void undo_command(const fs::path& destination, bool list, bool force, bool yes, bool dry_run,
                  bool json_output, int steps) {
    (void)yes;
    if (list) {
        const auto tl = load_history_timeline(destination, true);
        if (json_output) {
            std::cout << json_text(timeline_to_json(tl)) << std::flush;
        } else if (terminal::use_tui()) {
            tui::run_interactive_history(tl.root);
        } else {
            print_plain_timeline(tl);
        }
        return;
    }
    apply_history_steps(destination, /*is_undo=*/true, steps, force, dry_run);
}

void redo_command(const fs::path& destination, bool list, bool force, bool yes, bool dry_run,
                  bool json_output, int steps) {
    (void)yes;
    if (list) {
        const auto tl = load_history_timeline(destination, true);
        if (json_output) {
            std::cout << json_text(timeline_to_json(tl)) << std::flush;
        } else if (terminal::use_tui()) {
            tui::run_interactive_history(tl.root);
        } else {
            print_plain_timeline(tl);
        }
        return;
    }
    apply_history_steps(destination, /*is_undo=*/false, steps, force, dry_run);
}

} // namespace cmint
