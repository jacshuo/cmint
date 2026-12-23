#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cmint {
namespace {
fs::path checked_build_path(const fs::path& root, const std::string& name) {
    return project_path(root, name);
}

std::string fnv1a_hex(std::string_view data, std::uint64_t seed = 14695981039346656037ULL) {
    std::uint64_t hash = seed;
    for (unsigned char ch : data) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << hash;
    return out.str();
}

std::string hash_file_signature(const fs::path& path) {
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) return "missing";
    if (fs::is_symlink(st)) return "symlink";
    if (!fs::is_regular_file(st)) return "other";
    std::ifstream in(path, std::ios::binary);
    if (!in) return "unreadable";
    std::uint64_t hash = 14695981039346656037ULL;
    std::uint64_t total_size = 0;
    char buf[16384];
    while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
        const auto n = static_cast<std::size_t>(in.gcount());
        total_size += n;
        for (std::size_t i = 0; i < n; ++i) {
            hash ^= static_cast<unsigned char>(buf[i]);
            hash *= 1099511628211ULL;
        }
    }
    std::ostringstream out;
    out << total_size << ':' << std::hex << std::setfill('0') << std::setw(16) << hash;
    return out.str();
}

void collect_tree_file_digests(const fs::path& root, const fs::path& dir, std::map<std::string, std::string>& out) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || ec) return;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    while (it != end && !ec) {
        const auto& entry = *it;
        const auto rel = entry.path().lexically_relative(root).generic_string();
        if (entry.is_symlink(ec)) {
            out[rel] = "symlink";
            it.disable_recursion_pending();
        } else if (entry.is_regular_file(ec)) {
            out[rel] = hash_file_signature(entry.path());
        }
        it.increment(ec);
    }
}

Json read_optional_json(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return Json::object();
    try {
        return read_json(path);
    } catch (const std::exception&) {
        return Json::object();
    }
}

struct ConfigureFingerprint {
    std::string abi_key;
    std::string configure_key;
};

ConfigureFingerprint compute_configure_fingerprint(const fs::path& root, const Json& config, const Json& local) {
    Json abi = {
        {"local", local},
        {"standard", config.value("standard", 20)},
        {"libraryType", config.value("libraryType", "")},
        {"namespace", config.value("namespace", "")},
        {"tests", config.value("tests", false)},
        {"vcpkg", config.value("vcpkg", false)},
        {"vcpkgJson", hash_file_signature(root / "vcpkg.json")},
        {"dependencies", config.value("dependencies", Json::array())},
        {"vendors", config.value("vendors", Json::array())},
        {"presets", hash_file_signature(root / "CMakePresets.json")},
        {"userPresets", hash_file_signature(root / "CMakeUserPresets.json")},
        {"vcpkgRootEnv", environment("VCPKG_ROOT")}
    };
    const auto abi_key = fnv1a_hex(abi.dump());

    Json cfg = {
        {"abiKey", abi_key},
        {"cmakelists", hash_file_signature(root / "CMakeLists.txt")},
        {"cmintState", hash_file_signature(root / ".cmint/state.json")},
        {"cmintLocalState", hash_file_signature(root / ".cmint/local-state.json")},
        {"userCmake", hash_file_signature(root / "cmake/User.cmake")},
        {"targets", config.at("targets")},
        {"kits", config.value("kits", Json::array())},
        {"files", config.at("files")},
        {"testCases", config.value("testCases", Json::array())}
    };
    return {abi_key, fnv1a_hex(cfg.dump())};
}

std::map<std::string, std::string> compute_effective_target_digests(const fs::path& root, const Json& config) {
    std::map<std::string, const Json*> target_map;
    for (const auto& t : config.at("targets")) {
        target_map[t.at("name").get<std::string>()] = &t;
    }

    std::map<std::string, std::string> dep_hashes;
    for (const auto& dep : config.at("dependencies")) {
        const auto dep_hash = fnv1a_hex(dep.dump());
        for (const auto& imported : dep.at("targets")) {
            dep_hashes[imported.get<std::string>()] = dep_hash;
        }
    }

    std::map<std::string, std::string> vendor_hashes;
    for (const auto& v : config.value("vendors", Json::array())) {
        std::map<std::string, std::string> vfiles;
        auto scan_vendor_entry = [&](const std::string& raw) {
            const auto stripped = detail::strip_platform_and_config_prefixes(raw);
            if (stripped.empty()) return;
            const fs::path p(stripped);
            if (p.is_absolute() || detail::is_any_absolute_path(stripped)) return;
            const auto abs = root / p;
            std::error_code ec;
            if (fs::is_directory(abs, ec)) collect_tree_file_digests(root, abs, vfiles);
            else if (fs::exists(abs, ec)) vfiles[stripped] = hash_file_signature(abs);
        };
        for (const auto& inc : v.value("includeDirs", Json::array())) scan_vendor_entry(inc.get<std::string>());
        for (const auto& lib : v.value("libs", Json::array())) scan_vendor_entry(lib.get<std::string>());
        for (const auto& dll : v.value("runtimeLibs", Json::array())) scan_vendor_entry(dll.get<std::string>());
        if (v.contains("sourceDir") && v.at("sourceDir").is_string()) scan_vendor_entry(v.at("sourceDir").get<std::string>());
        Json vj = {{"vendor", v}, {"files", vfiles}};
        vendor_hashes[v.at("cmakeTarget").get<std::string>()] = fnv1a_hex(vj.dump());
    }

    std::map<std::string, std::string> own_digests;
    for (const auto& [tname, tptr] : target_map) {
        const auto& t = *tptr;
        std::map<std::string, std::string> target_files;
        const auto troot = t.value("root", std::string());
        if (troot.empty()) {
            collect_tree_file_digests(root, root / "include", target_files);
            collect_tree_file_digests(root, root / "src", target_files);
        } else {
            const auto base = root / troot;
            if (t.value("test", false)) {
                collect_tree_file_digests(root, base, target_files);
            } else {
                collect_tree_file_digests(root, base / "include", target_files);
                collect_tree_file_digests(root, base / "src", target_files);
            }
        }
        for (const auto& f : config.at("files")) {
            if (f.at("target") != tname) continue;
            const auto path_str = f.at("path").get<std::string>();
            target_files[path_str] = hash_file_signature(root / path_str);
        }
        for (const auto& pch : t.value("pch", Json::array())) {
            const auto p = pch.get<std::string>();
            if (!p.empty() && p.front() != '<') {
                target_files[p] = hash_file_signature(root / p);
            }
        }
        for (const auto& asset : t.value("assets", Json::array())) {
            const auto p = asset.get<std::string>();
            const auto abs = root / p;
            std::error_code ec;
            if (fs::is_directory(abs, ec)) collect_tree_file_digests(root, abs, target_files);
            else target_files[p] = hash_file_signature(abs);
        }
        std::map<std::string, std::string> ext_links;
        for (const auto& link : t.at("links")) {
            const auto lname = link.get<std::string>();
            if (dep_hashes.contains(lname)) ext_links[lname] = dep_hashes.at(lname);
            else if (vendor_hashes.contains(lname)) ext_links[lname] = vendor_hashes.at(lname);
        }
        Json own = {
            {"target", t},
            {"standard", config.value("standard", 20)},
            {"files", target_files},
            {"externalLinks", ext_links}
        };
        own_digests[tname] = fnv1a_hex(own.dump());
    }

    std::map<std::string, std::string> memo;
    std::set<std::string> visiting;
    std::function<std::string(const std::string&)> effective = [&](const std::string& name) -> std::string {
        if (memo.contains(name)) return memo.at(name);
        if (!target_map.contains(name) || !visiting.insert(name).second) return own_digests[name];
        Json node = Json::object();
        node["own"] = own_digests.at(name);
        Json deps_obj = Json::object();
        for (const auto& link : target_map.at(name)->at("links")) {
            const auto lname = link.get<std::string>();
            if (target_map.contains(lname)) deps_obj[lname] = effective(lname);
        }
        node["deps"] = deps_obj;
        visiting.erase(name);
        const auto d = fnv1a_hex(node.dump());
        memo[name] = d;
        return d;
    };

    for (const auto& [tname, _] : target_map) (void)effective(tname);
    return memo;
}

void run_build_tool(const std::vector<std::string>& arguments, const fs::path& root) {
    if (!is_json_mode()) {
        if (terminal::use_tui()) {
            std::string label = arguments.front();
            if (arguments.size() >= 2 && arguments[0] == "cmake" && arguments[1] == "--build") {
                label = "Building targets";
            } else if (arguments.size() >= 2 && arguments[0] == "cmake") {
                label = "Configuring CMake project";
            } else if (arguments[0] == "ctest") {
                label = "Running CTest suite";
            }
            const int code = tui::run_build_with_progress(label, arguments, root);
            if (code != 0)
                throw CmintError(ErrorCode::ToolFailed,
                                 arguments.front() + " failed with exit code " + std::to_string(code));
            return;
        }
        std::cout << "Running:";
        for (const auto& argument : arguments) std::cout << ' ' << argument;
        std::cout << '\n' << std::flush;
        const int code = run_passthrough(arguments, root);
        if (code != 0)
            throw CmintError(ErrorCode::ToolFailed,
                             arguments.front() + " failed with exit code " + std::to_string(code));
        return;
    }
    const auto result = run(arguments, root);
    if (result.code != 0) {
        const auto tail = result.output.size() > 1200
            ? result.output.substr(result.output.size() - 1200)
            : result.output;
        throw CmintError(ErrorCode::ToolFailed,
                         arguments.front() + " failed with exit code " + std::to_string(result.code) +
                         (tail.empty() ? "" : "\n" + tail));
    }
}

void mark_built_with_deps(const Json& config, const std::string& root_target,
                          const std::map<std::string, std::string>& digests,
                          Json& built_targets, std::set<std::string>& visited) {
    if (!visited.insert(root_target).second) return;
    if (digests.contains(root_target)) built_targets[root_target] = digests.at(root_target);
    const auto* t = detail::find_target(config, root_target);
    if (!t) return;
    for (const auto& link : t->at("links")) {
        const auto lname = link.get<std::string>();
        if (detail::find_target(config, lname))
            mark_built_with_deps(config, lname, digests, built_targets, visited);
    }
}

void invalidate_target_and_dependents(const Json& config, const std::string& target,
                                      Json& built_targets, std::set<std::string>& visited) {
    if (!visited.insert(target).second) return;
    built_targets.erase(target);
    for (const auto& t : config.at("targets")) {
        const auto& links = t.at("links");
        if (std::find(links.begin(), links.end(), target) != links.end()) {
            invalidate_target_and_dependents(config, t.at("name").get<std::string>(), built_targets, visited);
        }
    }
}
} // namespace

void sync_compile_commands(const fs::path& root) {
    const auto source = checked_build_path(root, "build/local/compile_commands.json");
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
    detail::atomic_write_file(checked_build_path(root, "compile_commands.json"), json_text(commands));
}

void build_lifecycle(const fs::path& input_root, const BuildOptions& options) {
    const auto root = resolve_project_root(input_root);
    const auto config = project_config(root);
    validate_config(config);

    if (options.test && !config.at("tests").get<bool>())
        throw CmintError(ErrorCode::ValidationError,
                         "Tests are disabled. Run: cmint set <directory> tests true");

    std::string test_target;
    if (options.test) {
        bool available = false;
        for (const auto& entry : config.value("testCases", Json::array())) {
            if (!options.test_name.empty() && entry.at("name") != options.test_name) continue;
            if (entry.at("enabled") == false) continue;
            available = true;
            if (!options.test_name.empty())
                test_target = entry.at("type") == "unit" ? entry.at("runner") : entry.at("target");
        }
        if (!available)
            throw CmintError(ErrorCode::NotFound,
                             "No enabled tests match; use list test and edit test --enabled true");
    }

    for (const auto& explicit_name : options.explicit_targets) {
        if (!detail::find_target(config, explicit_name))
            throw CmintError(ErrorCode::NotFound, "Unknown target: " + explicit_name);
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

    {
        detail::ScopedHistorySuppress suppress_build_history;
        save_project(root, config, local, false, false);
    }

    const auto build_dir = checked_build_path(root, "build/local");
    const auto configure_stamp_path = build_dir / ".cmint-configure-stamp.json";
    const auto target_stamp_path = build_dir / ".cmint-target-stamp.json";

    const bool cache_exists = fs::is_regular_file(build_dir / "CMakeCache.txt");
    const auto fp = compute_configure_fingerprint(root, config, local);
    const auto prev_cfg_stamp = read_optional_json(configure_stamp_path);
    const bool abi_changed = !cache_exists || prev_cfg_stamp.value("abiKey", std::string()) != fp.abi_key;
    const bool cfg_changed = abi_changed || prev_cfg_stamp.value("configureKey", std::string()) != fp.configure_key;

    const bool configure_only_cmd = !options.build && !options.test && options.explicit_targets.empty();
    const bool need_fresh = options.fresh || abi_changed;
    const bool need_configure = need_fresh || cfg_changed || configure_only_cmd;

    if (need_configure) {
        std::vector<std::string> cfg_cmd{"cmake"};
        if (need_fresh) cfg_cmd.push_back("--fresh");
        cfg_cmd.insert(cfg_cmd.end(), {"--preset", "local"});
        run_build_tool(cfg_cmd, root);
        sync_compile_commands(root);
        detail::atomic_write_file(configure_stamp_path, json_text(Json{
            {"abiKey", fp.abi_key},
            {"configureKey", fp.configure_key}
        }));
    } else if (!fs::is_regular_file(root / "compile_commands.json") &&
               fs::is_regular_file(build_dir / "compile_commands.json")) {
        sync_compile_commands(root);
    }

    Json target_stamp = (options.fresh || abi_changed)
        ? Json{{"builtTargets", Json::object()}}
        : read_optional_json(target_stamp_path);
    if (!target_stamp.contains("builtTargets") || !target_stamp.at("builtTargets").is_object())
        target_stamp = Json{{"builtTargets", Json::object()}};
    if (options.fresh || abi_changed) {
        std::error_code ec;
        fs::remove(target_stamp_path, ec);
    }

    if (options.build || options.test || !options.explicit_targets.empty()) {
        const auto digests = compute_effective_target_digests(root, config);
        auto& built_targets = target_stamp["builtTargets"];

        std::vector<std::string> targets_to_build;
        std::vector<std::string> skipped_interface_targets;
        auto push_target_if_dirty = [&](const std::string& name, bool is_explicit) {
            const auto* t = detail::find_target(config, name);
            if (!t) return;
            const bool dirty = options.fresh || built_targets.value(name, std::string()) != digests.at(name);
            if (!dirty) return;
            if (t->at("kind") == "INTERFACE") {
                skipped_interface_targets.push_back(name);
                if (is_explicit) {
                    // For explicit INTERFACE target builds, build dirty non-INTERFACE consumers instead.
                    for (const auto& consumer : config.at("targets")) {
                        if (consumer.at("kind") == "INTERFACE" || consumer.value("test", false)) continue;
                        const auto& clinks = consumer.at("links");
                        if (std::find(clinks.begin(), clinks.end(), name) != clinks.end()) {
                            const auto cname = consumer.at("name").get<std::string>();
                            if (options.fresh || built_targets.value(cname, std::string()) != digests.at(cname)) {
                                if (std::find(targets_to_build.begin(), targets_to_build.end(), cname) == targets_to_build.end())
                                    targets_to_build.push_back(cname);
                            }
                        }
                    }
                }
                return;
            }
            if (std::find(targets_to_build.begin(), targets_to_build.end(), name) == targets_to_build.end())
                targets_to_build.push_back(name);
        };

        if (!options.explicit_targets.empty()) {
            for (const auto& name : options.explicit_targets) push_target_if_dirty(name, true);
            if (targets_to_build.empty() && !options.fresh) {
                std::cout << "Target(s) already up to date.\n";
            }
        } else if (options.test) {
            if (!test_target.empty()) {
                push_target_if_dirty(test_target, false);
            } else {
                for (const auto& tc : config.value("testCases", Json::array())) {
                    if (tc.at("enabled") == false) continue;
                    const auto tt = tc.at("type") == "unit"
                        ? tc.at("runner").get<std::string>()
                        : tc.at("target").get<std::string>();
                    push_target_if_dirty(tt, false);
                }
            }
        } else {
            for (const auto& t : config.at("targets")) {
                const auto name = t.at("name").get<std::string>();
                if (t.value("test", false) && !options.build_all) continue;
                push_target_if_dirty(name, false);
            }
            if (targets_to_build.empty() && skipped_interface_targets.empty()) {
                std::cout << "Everything up to date.\n";
            } else if (targets_to_build.empty()) {
                std::cout << "Everything up to date (header-only targets synced).\n";
            }
        }

        if (!targets_to_build.empty()) {
            std::vector<std::string> build_cmd{"cmake", "--build", "--preset", "local", "--target"};
            for (const auto& logical : targets_to_build) {
                build_cmd.push_back(detail::cmake_target_name_by_logical(config, logical));
            }
            try {
                run_build_tool(build_cmd, root);
            } catch (...) {
                std::set<std::string> visited;
                for (const auto& failed : targets_to_build)
                    invalidate_target_and_dependents(config, failed, built_targets, visited);
                detail::atomic_write_file(target_stamp_path, json_text(target_stamp));
                throw;
            }
            std::set<std::string> visited;
            for (const auto& built : targets_to_build)
                mark_built_with_deps(config, built, digests, built_targets, visited);
            for (const auto& iface : skipped_interface_targets)
                built_targets[iface] = digests.at(iface);
            detail::atomic_write_file(target_stamp_path, json_text(target_stamp));
        } else if (!skipped_interface_targets.empty()) {
            for (const auto& iface : skipped_interface_targets)
                built_targets[iface] = digests.at(iface);
            detail::atomic_write_file(target_stamp_path, json_text(target_stamp));
        }
    }

    if (options.test) {
        std::vector<std::string> arguments{"ctest", "--preset", "local", "--no-tests=error"};
        if (!options.test_name.empty()) arguments.insert(arguments.end(), {"-R", "^" + options.test_name + "$"});
        run_build_tool(arguments, root);
    }
}

void configure_project(const fs::path& input_root, bool build, bool test, const std::string& test_name) {
    BuildOptions options;
    options.build = build;
    options.test = test;
    options.test_name = test_name;
    build_lifecycle(input_root, options);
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
        BuildOptions options;
        options.build = true;
        options.explicit_targets = {selected};
        build_lifecycle(root, options);
    }

    const std::string ext = host_os() == "Windows" ? ".exe" : "";
    const auto binary = checked_build_path(root, "build/local/bin/" + selected + ext);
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
        const auto path = checked_build_path(root, relative);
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

    const auto build_dir = checked_build_path(root, "build/local");
    if (!no_build) {
        BuildOptions options;
        options.build = true;
        build_lifecycle(root, options);
    } else if (!fs::is_regular_file(build_dir / "CMakeCache.txt")) {
        throw CmintError(ErrorCode::ValidationError,
                         "Project is not configured/built yet. Run 'cmint build' or omit --no-build.");
    }

    const auto destination = prefix_arg.empty()
        ? (root / "dist" / config.at("name").get<std::string>()).lexically_normal()
        : detail::normalize_root_path(fs::path(prefix_arg));
    const std::vector<std::string> install_cmd{"cmake", "--install", build_dir.string(), "--prefix", destination.string()};
    run_build_tool(install_cmd, root);
    std::cout << "Installed to: " << destination.string() << '\n';
}
} // namespace cmint
