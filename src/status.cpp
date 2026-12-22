#include "structure_internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <iostream>
#include <set>
#include <sstream>

namespace cmint {
using detail::to_lower_copy;
using namespace structure_detail;

void status_command(const fs::path& destination, bool sync, bool yes, bool dry_run, bool json_output) {
    const auto root = resolve_project_root(destination);
    const auto original_config = project_config(root);
    auto config = original_config;
    validate_config(config);

    std::set<std::string> registered_lower;
    Json missing = Json::array();
    for (const auto& f : config.at("files")) {
        const auto rel = f.at("path").get<std::string>();
        const auto full = project_path(root, rel);
        if (!fs::is_regular_file(full)) {
            missing.push_back(f);
        } else {
            registered_lower.insert(to_lower_copy(rel));
        }
    }

    // Scan each target's src/ and include/ trees for untracked C++ sources/headers.
    Json untracked = Json::array();
    Json skipped = Json::array();
    std::set<std::string> seen_untracked;
    const auto hdr_ext = header_extension(config);
    const bool use_traditional_guard = header_guard(config) == "guard";
    std::set<std::string> used_guards;
    if (use_traditional_guard) {
        std::set<std::string> missing_set;
        for (const auto& mf : missing) missing_set.insert(mf.at("path").get<std::string>());
        for (const auto& f : config.at("files")) {
            const auto p = f.at("path").get<std::string>();
            if (!missing_set.contains(p) && header_like(p)) used_guards.insert(source_guard(p));
        }
    }

    for (const auto& t : config.at("targets")) {
        const auto tname = t.at("name").get<std::string>();
        const auto kind = t.at("kind").get<std::string>();
        const auto inc_prefix = prefix(t) + "include/";
        const auto gen_version = inc_prefix + include_prefix(t) + "/version" + hdr_ext;
        const auto gen_export = inc_prefix + include_prefix(t) + "/export" + hdr_ext;
        for (const auto& rel : source_files(root, t)) {
            const auto key = to_lower_copy(rel);
            if (registered_lower.contains(key) || !seen_untracked.insert(key).second) continue;
            try {
                (void)normalize_source_path(rel);
            } catch (...) {
                skipped.push_back({{"path", rel}, {"reason", "invalid-path"}});
                continue;
            }
            // Never auto-register implementation files inside include/ or files colliding with generated headers.
            if (implementation(rel) && rel.starts_with(inc_prefix)) continue;
            if (kind != "EXECUTABLE") {
                if (key == to_lower_copy(gen_version)) continue;
                if (kind != "INTERFACE" && key == to_lower_copy(gen_export)) continue;
            }
            if (kind == "INTERFACE" && (implementation(rel) || !rel.starts_with(inc_prefix))) continue;
            if (use_traditional_guard && header_like(rel)) {
                const auto g = source_guard(rel);
                if (!used_guards.insert(g).second) {
                    skipped.push_back({{"path", rel}, {"reason", "duplicate-header-guard"}});
                    continue;
                }
            }

            std::string vis;
            std::string matched_kit;
            const auto src_prefix = prefix(t) + "src/";
            const auto int_prefix = src_prefix + "internal/";
            if (kind == "EXECUTABLE") {
                vis = "internal";
                for (const auto& k : config.at("kits")) {
                    if (k.at("target") != tname) continue;
                    const auto kname = k.at("name").get<std::string>();
                    if (rel.starts_with(file_base(t, "internal", kname))) {
                        matched_kit = kname;
                        break;
                    }
                }
            } else if (rel.starts_with(inc_prefix)) {
                vis = "public";
                for (const auto& k : config.at("kits")) {
                    if (k.at("target") != tname || k.at("visibility") != "public") continue;
                    const auto kname = k.at("name").get<std::string>();
                    if (rel.starts_with(file_base(t, "public", kname))) {
                        matched_kit = kname;
                        break;
                    }
                }
            } else if (rel.starts_with(int_prefix)) {
                vis = "internal";
                for (const auto& k : config.at("kits")) {
                    if (k.at("target") != tname || k.at("visibility") != "internal") continue;
                    const auto kname = k.at("name").get<std::string>();
                    if (rel.starts_with(file_base(t, "internal", kname))) {
                        matched_kit = kname;
                        break;
                    }
                }
            } else if (rel.starts_with(src_prefix)) {
                if (!implementation(rel)) {
                    skipped.push_back({{"path", rel}, {"reason", "header-outside-include-or-internal"}});
                    continue;
                }
                vis = "public";
                for (const auto& k : config.at("kits")) {
                    if (k.at("target") != tname || k.at("visibility") != "public") continue;
                    const auto kname = k.at("name").get<std::string>();
                    if (rel.starts_with(source_base(t, "public", kname))) {
                        matched_kit = kname;
                        break;
                    }
                }
            } else {
                continue;
            }
            untracked.push_back({{"path", rel}, {"target", tname}, {"visibility", vis}, {"kit", matched_kit}});
        }
    }

    std::set<std::string> missing_paths;
    for (const auto& f : missing) missing_paths.insert(f.at("path").get<std::string>());
    Json pruned_classes = Json::array();
    for (const auto& cls : config.at("classes")) {
        const auto hdr = cls.at("header").get<std::string>();
        const auto src = cls.at("source").get<std::string>();
        const bool hdr_missing = missing_paths.contains(hdr);
        const bool src_missing = !src.empty() && missing_paths.contains(src);
        if (hdr_missing || src_missing) {
            pruned_classes.push_back({
                {"name", cls.at("name")},
                {"header", hdr},
                {"source", src},
                {"headerMissing", hdr_missing},
                {"sourceMissing", src_missing}
            });
        }
    }

    // Find dependencies declared in vcpkg.json but not linked to any target.
    Json unused_deps = Json::array();
    for (const auto& dep : config.at("dependencies")) {
        if (dep.at("targets").empty()) continue;
        bool used = false;
        for (const auto& t : config.at("targets")) {
            for (const auto& imported : dep.at("targets")) {
                if (std::find(t.at("links").begin(), t.at("links").end(), imported) != t.at("links").end()) {
                    used = true;
                    break;
                }
            }
            if (used) break;
        }
        if (!used) unused_deps.push_back(dep.at("port"));
    }

    const bool unpinned_baseline = config.at("vcpkg").get<bool>() && config.at("baseline").get<std::string>().empty();
    const bool clean = untracked.empty() && missing.empty() && unused_deps.empty() && !unpinned_baseline;

    if (json_output && !sync) {
        Json report{
            {"root", root.generic_string()},
            {"clean", clean},
            {"untrackedFiles", untracked},
            {"missingFiles", missing},
            {"unusedDependencies", unused_deps},
            {"unpinnedBaseline", unpinned_baseline}
        };
        if (!skipped.empty()) report["skippedFiles"] = skipped;
        if (!pruned_classes.empty()) report["prunedClasses"] = pruned_classes;
        std::cout << json_text(report);
        return;
    }

    auto emit_partial_class_warnings = [&](bool also_cerr) {
        for (const auto& pc : pruned_classes) {
            const bool hdr_missing = pc.at("headerMissing").get<bool>();
            const bool src_missing = pc.at("sourceMissing").get<bool>();
            if (hdr_missing == src_missing) continue;
            const auto surviving = hdr_missing ? pc.at("source").get<std::string>()
                                               : pc.at("header").get<std::string>();
            const std::string msg = "Pruned class '" + pc.at("name").get<std::string>() + "' because its " +
                                    (hdr_missing ? "header" : "source") + " is missing (" + surviving +
                                    " still exists on disk).";
            record_warning(msg);
            if (also_cerr) std::cerr << "Warning: " << msg << '\n';
        }
    };

    if (json_output && sync) {
        struct JsonSyncGuard {
            bool prev_json{is_json_mode()};
            std::streambuf* old_cout{nullptr};
            std::ostringstream sink;
            JsonSyncGuard() {
                set_json_mode(true);
                begin_change_tracking();
                begin_warning_tracking();
                old_cout = std::cout.rdbuf(sink.rdbuf());
            }
            ~JsonSyncGuard() {
                if (old_cout) std::cout.rdbuf(old_cout);
                (void)end_change_tracking();
                (void)end_warning_tracking();
                set_json_mode(prev_json);
            }
        } guard;

        if (!untracked.empty() || !missing.empty()) {
            if (!yes && !dry_run && !confirm("Sync project registry with disk files above", true))
                throw InputCancelled("Cancelled; project unchanged");
            auto& files = config["files"];
            files.erase(std::remove_if(files.begin(), files.end(), [&](const Json& f) {
                return missing_paths.contains(f.at("path").get<std::string>());
            }), files.end());
            auto& classes = config["classes"];
            classes.erase(std::remove_if(classes.begin(), classes.end(), [&](const Json& cls) {
                const auto hdr = cls.at("header").get<std::string>();
                const auto src = cls.at("source").get<std::string>();
                return missing_paths.contains(hdr) || (!src.empty() && missing_paths.contains(src));
            }), classes.end());
            emit_partial_class_warnings(false);
            for (const auto& f : untracked) files.push_back(f);
            validate_config(config);
            save_project(root, config, local_config(root), false, dry_run, {}, {}, original_config);
        }
        std::cout.rdbuf(guard.old_cout);
        guard.old_cout = nullptr;
        const auto changed = end_change_tracking();
        const auto warnings = end_warning_tracking();
        Json payload{
            {"ok", true},
            {"command", "status"},
            {"dryRun", dry_run},
            {"synced", !untracked.empty() || !missing.empty()},
            {"changedFiles", changed},
            {"registeredFiles", untracked},
            {"prunedFiles", missing},
            {"prunedClasses", pruned_classes}
        };
        if (!skipped.empty()) payload["skippedFiles"] = skipped;
        if (!warnings.empty()) payload["warnings"] = warnings;
        std::cout << json_text(payload);
        return;
    }

    std::cout << terminal::color(terminal::heading) << "Project status: " << config.at("name").get<std::string>()
              << terminal::color(terminal::reset) << " (" << root.string() << ")\n";
    if (!untracked.empty()) {
        std::cout << "\n  Untracked source files (" << untracked.size() << "):\n";
        for (const auto& f : untracked) {
            std::cout << "    + " << f.at("path").get<std::string>()
                      << "  [" << f.at("target").get<std::string>() << ", " << f.at("visibility").get<std::string>()
                      << (f.at("kit").get<std::string>().empty() ? "" : ", kit=" + f.at("kit").get<std::string>())
                      << "]\n";
        }
    }
    if (!skipped.empty()) {
        std::cout << "\n  Skipped untracked files (" << skipped.size() << "):\n";
        for (const auto& sf : skipped) {
            std::cout << "    ! " << sf.at("path").get<std::string>()
                      << "  (" << sf.at("reason").get<std::string>() << ")\n";
        }
    }
    if (!missing.empty()) {
        std::cout << "\n  Missing registered files (" << missing.size() << "):\n";
        for (const auto& f : missing) {
            std::cout << "    - " << f.at("path").get<std::string>()
                      << "  [" << f.at("target").get<std::string>() << "]\n";
        }
    }
    if (!pruned_classes.empty()) {
        std::cout << "\n  Classes with missing files (" << pruned_classes.size() << "):\n";
        for (const auto& pc : pruned_classes) {
            std::cout << "    - " << pc.at("name").get<std::string>() << '\n';
        }
    }
    if (!unused_deps.empty()) {
        std::cout << "\n  Unlinked dependencies (" << unused_deps.size() << "):\n";
        for (const auto& p : unused_deps)
            std::cout << "    ! " << p.get<std::string>()
                      << "  (run 'cmint deps edit " << p.get<std::string>() << "' or remove)\n";
    }
    if (unpinned_baseline) {
        std::cout << "\n  vcpkg baseline: not pinned (run 'cmint baseline' for reproducible builds)\n";
    }
    if (clean) {
        std::cout << "  Workspace is clean and in sync.\n";
        return;
    }
    if (!sync) {
        if (!untracked.empty() || !missing.empty())
            std::cout << "\n  Run 'cmint status --sync' to register untracked files and prune missing entries.\n";
        return;
    }

    if (untracked.empty() && missing.empty()) {
        std::cout << "\n  No source file drift to sync.\n";
        return;
    }
    if (!yes && !dry_run && !confirm("Sync project registry with disk files above", true))
        throw InputCancelled("Cancelled; project unchanged");

    auto& files = config["files"];
    files.erase(std::remove_if(files.begin(), files.end(), [&](const Json& f) {
        return missing_paths.contains(f.at("path").get<std::string>());
    }), files.end());
    auto& classes = config["classes"];
    classes.erase(std::remove_if(classes.begin(), classes.end(), [&](const Json& cls) {
        const auto hdr = cls.at("header").get<std::string>();
        const auto src = cls.at("source").get<std::string>();
        return missing_paths.contains(hdr) || (!src.empty() && missing_paths.contains(src));
    }), classes.end());
    emit_partial_class_warnings(true);
    for (const auto& f : untracked) {
        files.push_back(f);
    }

    validate_config(config);
    save_project(root, config, local_config(root), false, dry_run, {}, {}, original_config);
}

} // namespace cmint
