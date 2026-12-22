#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace cmint {
namespace {
bool is_compiler_wrapper(const fs::path& path) {
    const auto check = [&](const fs::path& candidate) {
        const auto name = detail::to_lower_copy(candidate.filename().string());
        return name == "ccache" || name == "ccache.exe" ||
               name == "sccache" || name == "sccache.exe" ||
               name == "distcc" || name == "icecc";
    };
    if (check(path)) return true;
    std::error_code ec;
    const auto resolved = fs::weakly_canonical(path, ec);
    return !ec && check(resolved);
}

std::string detect_unix_compiler_family(const std::string& hint_family, const std::string& version_output) {
    const auto lower = detail::to_lower_copy(version_output);
    if (lower.find("apple clang") != std::string::npos || lower.find("clang version") != std::string::npos) {
        return "clang";
    }
    if (lower.find("free software foundation") != std::string::npos || lower.find("(gcc)") != std::string::npos) {
        return "gcc";
    }
    return hint_family;
}

bool is_runnable_tool(const fs::path& path) {
    if (path.empty()) return false;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return false;
    try {
        const auto result = run({path.string(), "--version"}, {}, {}, 10);
        return result.code == 0 && !trim(result.output).empty();
    } catch (const std::exception&) {
        return false;
    }
}

std::string normalize_tool_path(const fs::path& path) {
    std::error_code ec;
    const auto abs = fs::absolute(path, ec);
    if (ec) return path.lexically_normal().generic_string();
    return abs.lexically_normal().generic_string();
}

std::string find_verified_gdb() {
    const auto candidate = find_program("gdb");
    if (!is_runnable_tool(candidate)) return "";
    return normalize_tool_path(candidate);
}

std::string find_verified_lldb_dap() {
    std::vector<fs::path> candidates;
    if (const auto from_path = find_program("lldb-dap"); !from_path.empty()) {
        candidates.push_back(from_path);
    }
    const auto os = host_os();
    if (os == "Darwin") {
        candidates.emplace_back("/opt/homebrew/opt/llvm/bin/lldb-dap");
        candidates.emplace_back("/usr/local/opt/llvm/bin/lldb-dap");
        try {
            const auto xcrun = run({"xcrun", "-f", "lldb-dap"}, {}, {}, 5);
            if (xcrun.code == 0) {
                const auto resolved = trim(xcrun.output.substr(0, xcrun.output.find('\n')));
                if (!resolved.empty()) candidates.emplace_back(resolved);
            }
        } catch (const std::exception&) {
        }
    } else if (os == "Linux") {
        for (const auto* name : {"lldb-dap-20", "lldb-dap-19", "lldb-dap-18"}) {
            if (const auto found = find_program(name); !found.empty()) {
                candidates.push_back(found);
            }
        }
    }
    for (const auto& candidate : candidates) {
        if (is_runnable_tool(candidate)) {
            return normalize_tool_path(candidate);
        }
    }
    return "";
}

std::set<std::string> collect_vscode_extensions(bool& any_dir_found) {
    any_dir_found = false;
    std::set<std::string> ids;
    std::vector<fs::path> dirs;
    const auto override_dir = environment("CMINT_VSCODE_EXTENSIONS_DIR");
    if (!override_dir.empty()) {
        dirs.emplace_back(override_dir);
    } else {
        if (const auto env_ext = environment("VSCODE_EXTENSIONS"); !env_ext.empty()) {
            dirs.emplace_back(env_ext);
        }
        std::string home;
        if (host_os() == "Windows") {
            home = environment("USERPROFILE");
            if (home.empty()) {
                const auto drive = environment("HOMEDRIVE");
                const auto path = environment("HOMEPATH");
                if (!drive.empty() && !path.empty()) home = drive + path;
            }
        } else {
            home = environment("HOME");
        }
        if (!home.empty()) {
            const fs::path home_path(home);
            dirs.push_back(home_path / ".vscode/extensions");
            dirs.push_back(home_path / ".vscode-insiders/extensions");
            if (host_os() != "Windows") {
                dirs.push_back(home_path / ".vscode-server/extensions");
            }
        }
    }

    for (const auto& dir : dirs) {
        std::error_code dir_ec;
        if (!fs::is_directory(dir, dir_ec) || dir_ec) continue;
        any_dir_found = true;

        bool parsed_manifest = false;
        const auto manifest = dir / "extensions.json";
        std::error_code manifest_ec;
        if (fs::is_regular_file(manifest, manifest_ec) && !manifest_ec) {
            try {
                const auto json = Json::parse(read_text(manifest), nullptr, false);
                if (!json.is_discarded() && json.is_array()) {
                    parsed_manifest = true;
                    for (const auto& entry : json) {
                        if (!entry.is_object()) continue;
                        if (!entry.contains("identifier") || !entry.at("identifier").is_object()) continue;
                        const auto& identifier = entry.at("identifier");
                        if (!identifier.contains("id") || !identifier.at("id").is_string()) continue;
                        fs::path ext_path;
                        if (entry.contains("relativeLocation") && entry.at("relativeLocation").is_string()) {
                            ext_path = dir / entry.at("relativeLocation").get<std::string>();
                        } else if (entry.contains("location") && entry.at("location").is_object() &&
                                   entry.at("location").contains("fsPath") &&
                                   entry.at("location").at("fsPath").is_string()) {
                            ext_path = entry.at("location").at("fsPath").get<std::string>();
                        }
                        std::error_code ext_ec;
                        if (!ext_path.empty() && fs::is_directory(ext_path, ext_ec) && !ext_ec) {
                            ids.insert(detail::to_lower_copy(identifier.at("id").get<std::string>()));
                        }
                    }
                }
            } catch (const std::exception&) {
            }
        }
        if (parsed_manifest) continue;

        std::set<std::string> obsolete;
        const auto obsolete_file = dir / ".obsolete";
        std::error_code obs_ec;
        if (fs::is_regular_file(obsolete_file, obs_ec) && !obs_ec) {
            try {
                const auto json = Json::parse(read_text(obsolete_file), nullptr, false);
                if (!json.is_discarded() && json.is_object()) {
                    for (auto it = json.begin(); it != json.end(); ++it) {
                        if (it.value().is_boolean() && it.value().get<bool>()) {
                            obsolete.insert(it.key());
                        }
                    }
                }
            } catch (const std::exception&) {
            }
        }

        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, dir_ec);
        for (; !dir_ec && it != fs::directory_iterator(); it.increment(dir_ec)) {
            std::error_code item_ec;
            if (!it->is_directory(item_ec) || item_ec) continue;
            const auto name = it->path().filename().string();
            if (name.empty() || name.front() == '.' || obsolete.contains(name)) continue;
            const auto pkg = it->path() / "package.json";
            std::error_code pkg_ec;
            if (!fs::is_regular_file(pkg, pkg_ec) || pkg_ec) continue;
            try {
                const auto json = Json::parse(read_text(pkg), nullptr, false);
                if (json.is_discarded() || !json.is_object()) continue;
                if (json.contains("publisher") && json.at("publisher").is_string() &&
                    json.contains("name") && json.at("name").is_string()) {
                    ids.insert(detail::to_lower_copy(
                        json.at("publisher").get<std::string>() + "." +
                        json.at("name").get<std::string>()));
                }
            } catch (const std::exception&) {
            }
        }
    }
    return ids;
}
} // namespace

DebuggerInfo resolve_debugger(const DebuggerEnvironment& env) {
    if (env.host == "Darwin") {
        if (env.has_codelldb) {
            return {"codelldb", "", "CodeLLDB (vadimcn.vscode-lldb)", ""};
        }
        if (env.has_lldb_dap_ext && !env.lldb_dap_path.empty()) {
            return {"lldb-dap", env.lldb_dap_path,
                    "LLDB DAP (llvm-vs-code-extensions.lldb-dap: " + env.lldb_dap_path + ")", ""};
        }
        if (env.has_lldb_dap_ext && env.lldb_dap_path.empty()) {
            return {"none", "", "none (no valid macOS VS Code debug adapter detected)",
                    "VS Code extension 'llvm-vs-code-extensions.lldb-dap' is installed, but no working 'lldb-dap' "
                    "binary was found. Install Xcode Command Line Tools or Homebrew LLVM, or install CodeLLDB "
                    "('code --install-extension vadimcn.vscode-lldb'), then re-run 'cmint local --yes'."};
        }
        return {"none", "", "none (no valid macOS VS Code debug adapter detected)",
                "No usable VS Code debugger was detected for macOS (checked CodeLLDB 'vadimcn.vscode-lldb' and "
                "LLDB DAP 'llvm-vs-code-extensions.lldb-dap'; 'ms-vscode.cpptools'/'lldb-mi' is skipped because "
                "it fails on macOS PATH entries containing spaces). Install CodeLLDB "
                "('code --install-extension vadimcn.vscode-lldb') and re-run 'cmint local --yes'."};
    }
    if (env.host == "Windows") {
        if (env.has_cpptools) {
            return {"cppvsdbg", "", "Microsoft C/C++ Visual Studio Debugger (ms-vscode.cpptools)", ""};
        }
        if (env.has_codelldb) {
            return {"codelldb", "", "CodeLLDB (vadimcn.vscode-lldb)", ""};
        }
        if (env.has_lldb_dap_ext && !env.lldb_dap_path.empty()) {
            return {"lldb-dap", env.lldb_dap_path,
                    "LLDB DAP (llvm-vs-code-extensions.lldb-dap: " + env.lldb_dap_path + ")", ""};
        }
        return {"none", "", "none (no valid Windows VS Code debug adapter detected)",
                "No usable VS Code debugger was detected for Windows. Install the C/C++ extension "
                "('code --install-extension ms-vscode.cpptools') or CodeLLDB "
                "('code --install-extension vadimcn.vscode-lldb'), then re-run 'cmint local --yes'."};
    }
    if (!env.gdb_path.empty() && env.has_cpptools) {
        return {"gdb", env.gdb_path, "GDB via ms-vscode.cpptools (" + env.gdb_path + ")", ""};
    }
    if (env.has_codelldb) {
        return {"codelldb", "", "CodeLLDB (vadimcn.vscode-lldb)", ""};
    }
    if (env.has_lldb_dap_ext && !env.lldb_dap_path.empty()) {
        return {"lldb-dap", env.lldb_dap_path,
                "LLDB DAP (llvm-vs-code-extensions.lldb-dap: " + env.lldb_dap_path + ")", ""};
    }
    if (!env.gdb_path.empty()) {
        if (env.has_vscode_extensions_dir) {
            return {"gdb", env.gdb_path, "GDB (" + env.gdb_path + "; ms-vscode.cpptools not detected)",
                    "GDB was found at " + env.gdb_path + ", but VS Code extension 'ms-vscode.cpptools' was not "
                    "detected. Install 'ms-vscode.cpptools' or CodeLLDB ('vadimcn.vscode-lldb') before debugging "
                    "in VS Code."};
        }
        return {"gdb", env.gdb_path, "GDB (" + env.gdb_path + ")", ""};
    }
    return {"none", "", "none (no usable Linux debugger detected)",
            "No usable Linux debugger was detected. Install 'gdb' (with VS Code extension 'ms-vscode.cpptools') "
            "or CodeLLDB ('code --install-extension vadimcn.vscode-lldb'), then re-run 'cmint local --yes'."};
}

DebuggerInfo discover_debugger(const std::string& family) {
    bool any_dir_found = false;
    const auto extensions = collect_vscode_extensions(any_dir_found);
    DebuggerEnvironment env;
    env.host = host_os();
    env.family = family;
    env.has_codelldb = extensions.contains("vadimcn.vscode-lldb");
    env.has_lldb_dap_ext = extensions.contains("llvm-vs-code-extensions.lldb-dap");
    env.has_cpptools = extensions.contains("ms-vscode.cpptools");
    env.has_vscode_extensions_dir = any_dir_found;
    env.lldb_dap_path = find_verified_lldb_dap();
    env.gdb_path = find_verified_gdb();
    return resolve_debugger(env);
}

std::vector<Toolchain> discover_toolchains() {
    std::vector<Toolchain> result;
    std::set<std::string> seen_paths;
    std::set<std::string> seen_identities;
    const auto ninja = find_program("ninja").generic_string();
    auto add = [&](const fs::path& path, const std::string& hint_family,
                   const std::string& architecture, const std::string& setup,
                   const std::string& ninja_path) {
        if (path.empty()) return;
        std::error_code file_ec;
        if (!fs::is_regular_file(path, file_ec) || file_ec || is_compiler_wrapper(path)) return;
        // Preserve symlink filename (e.g. clang++ -> clang-22) so Clang invokes its C++ driver.
        const auto normalized = fs::absolute(path, file_ec).lexically_normal().generic_string();
        if (file_ec) return;
        std::error_code ec;
        const auto canonical = fs::weakly_canonical(path, ec).generic_string();
        const auto dedup_key = (ec ? normalized : canonical) + "|" + path.filename().string();
        if (!seen_paths.insert(dedup_key).second) return;
        ProcessResult version{};
        try {
            version = run({normalized, hint_family == "msvc" ? "/Bv" : "--version"}, {}, {}, 10);
        } catch (const std::exception& err) {
            std::cerr << "Warning: skipping unusable compiler " << normalized << "\n"
                      << err.what() << '\n';
            return;
        }
        // cl /Bv prints its version but returns nonzero without an input source.
        if ((version.code != 0 && hint_family != "msvc") || trim(version.output).empty()) {
            std::cerr << "Warning: skipping unusable compiler " << normalized << "\n"
                      << version.output << '\n';
            return;
        }
        const auto first = trim(version.output.substr(0, version.output.find('\n')));
        const auto first_lower = detail::to_lower_copy(first);
        if (first_lower.find("ccache") != std::string::npos ||
            first_lower.find("sccache") != std::string::npos)
            return;

        const std::string family = (hint_family == "msvc" || hint_family == "clang-cl")
            ? hint_family
            : detect_unix_compiler_family(hint_family, version.output);

        const std::string semantic_key = family + "|" + architecture + "|" + first;
        if (host_os() == "Darwin" && path.filename() == "g++" && family == "clang" &&
            seen_identities.contains(semantic_key)) {
            return;
        }
        if (normalized == "/usr/bin/g++" && family == "clang" &&
            seen_identities.contains(semantic_key)) {
            return;
        }
        seen_identities.insert(semantic_key);
        result.push_back({std::to_string(result.size() + 1), family, normalized, first,
                          architecture, setup, ninja_path});
    };

    if (host_os() == "Windows") {
        const auto prog_x86 = environment("ProgramFiles(x86)");
        std::error_code vs_ec;
        if (!prog_x86.empty()) {
            auto vswhere = fs::path(prog_x86) / "Microsoft Visual Studio/Installer/vswhere.exe";
            if (fs::is_regular_file(vswhere, vs_ec) && !vs_ec) {
                try {
                    auto installations = run({vswhere.string(), "-all", "-products", "*",
                        "-requiresAny", "-requires",
                        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                        "Microsoft.VisualStudio.Component.VC.Tools.ARM64",
                        "-format", "json", "-utf8"}, {}, {}, 15);
                    if (installations.code != 0) {
                        std::cerr << "Warning: vswhere failed (exit " << installations.code
                                  << "); falling back to PATH discovery.\n";
                    } else {
                        const auto json_start = installations.output.find('[');
                        const auto parsed = json_start == std::string::npos
                            ? Json()
                            : Json::parse(installations.output.substr(json_start), nullptr, false);
                        if (parsed.is_discarded() || !parsed.is_array()) {
                            std::cerr << "Warning: invalid vswhere JSON output; falling back to PATH discovery.\n";
                        } else {
                            for (const auto& installation : parsed) {
                                const fs::path base = installation.at("installationPath").get<std::string>();
                                const auto setup = (base / "Common7/Tools/VsDevCmd.bat").generic_string();
                                auto bundled = base / "Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe";
                                std::error_code b_ec;
                                const auto selected_ninja = ninja.empty() && fs::is_regular_file(bundled, b_ec) && !b_ec
                                    ? bundled.generic_string() : ninja;
                                const auto msvc = base / "VC/Tools/MSVC";
                                std::error_code m_ec;
                                if (fs::is_directory(msvc, m_ec) && !m_ec) {
                                    std::vector<fs::path> versions;
                                    fs::directory_iterator it(msvc, fs::directory_options::skip_permission_denied, m_ec);
                                    for (; !m_ec && it != fs::directory_iterator(); it.increment(m_ec)) {
                                        std::error_code item_ec;
                                        if (it->is_directory(item_ec) && !item_ec) versions.push_back(it->path());
                                    }
                                    std::sort(versions.rbegin(), versions.rend());
                                    for (const auto& version : versions) {
                                        const auto host = host_arch() == "arm64" ? "Hostarm64" : "Hostx64";
                                        auto compiler = version / "bin" / host / host_arch() / "cl.exe";
                                        std::error_code c_ec;
                                        if (!fs::is_regular_file(compiler, c_ec) || c_ec)
                                            compiler = version / "bin/Hostx64" / host_arch() / "cl.exe";
                                        add(compiler, "msvc", host_arch(), setup, selected_ninja);
                                    }
                                }
                                auto llvm = base / "VC/Tools/Llvm/x64/bin/clang-cl.exe";
                                if (host_arch() == "arm64") llvm = base / "VC/Tools/Llvm/ARM64/bin/clang-cl.exe";
                                add(llvm, "clang-cl", host_arch(), setup, selected_ninja);
                            }
                        }
                    }
                } catch (const std::exception& err) {
                    std::cerr << "Warning: vswhere probe failed (" << err.what()
                              << "); falling back to PATH discovery.\n";
                }
            }
        }
        add(find_program("cl"), "msvc", host_arch(), "", ninja);
        add(find_program("clang-cl"), "clang-cl", host_arch(), "", ninja);
    } else {
        const auto preferred = host_os() == "Darwin" ? "clang++" : "g++";
        add(find_program(preferred), preferred == std::string("g++") ? "gcc" : "clang",
            host_arch(), "", ninja);
        std::set<fs::path> directories{"/usr/bin", "/usr/local/bin", "/opt/homebrew/bin",
                                       "/opt/homebrew/opt/llvm/bin", "/usr/local/opt/llvm/bin"};
        for (const auto& directory : split(environment("PATH"), ':'))
            if (!directory.empty()) directories.insert(directory);
        static const std::regex compiler_name(R"((g\+\+|clang\+\+)(-[0-9]+)?)");
        for (const auto& directory : directories) {
            std::error_code dir_ec;
            if (!fs::is_directory(directory, dir_ec) || dir_ec) continue;
            fs::directory_iterator it(directory, fs::directory_options::skip_permission_denied, dir_ec);
            if (dir_ec) continue;
            for (; it != fs::directory_iterator(); it.increment(dir_ec)) {
                if (dir_ec) break;
                const auto name = it->path().filename().string();
                if (std::regex_match(name, compiler_name))
                    add(it->path(), name.starts_with("g++") ? "gcc" : "clang",
                        host_arch(), "", ninja);
            }
        }
    }
    return result;
}

Json select_local(const std::vector<Toolchain>& tools, const std::string& id) {
    if (tools.empty()) throw CmintError(ErrorCode::NotFound,
        "No supported compiler found. Install VS C++ Build Tools, GCC or Clang; run cmint doctor.");
    const auto selected = id.empty() ? tools.begin() :
        std::find_if(tools.begin(), tools.end(), [&](const Toolchain& tool) { return tool.id == id; });
    if (selected == tools.end()) throw CmintError(ErrorCode::NotFound, "Unknown toolchain ID: " + id);
    Json env = Json::object();
    if (!selected->setup.empty()) {
#ifdef _WIN32
        if (selected->setup.find_first_of("\"%!\r\n") != std::string::npos)
            throw CmintError(ErrorCode::ValidationError,
                             "Unsupported shell characters in Visual Studio installation path");
        std::string options = " -no_logo -arch=" + selected->architecture +
            " -host_arch=" + host_arch();
        if (selected->family == "msvc") {
            const auto version = fs::path(selected->compiler).parent_path().parent_path()
                .parent_path().parent_path().filename().string();
            static const std::regex msvc_ver_re("^[0-9]+(\\.[0-9]+)*$");
            if (!std::regex_match(version, msvc_ver_re))
                throw CmintError(ErrorCode::ValidationError,
                                 "Invalid MSVC toolset version directory: " + version);
            options += " -vcvars_ver=" + version;
        }
        // Switch console output pipe to UTF-8 so non-ASCII PATH/INCLUDE/LIB entries serialize safely.
        auto result = run({environment("ComSpec").empty() ? "cmd.exe" : environment("ComSpec"),
            "/d", "/s", "/c", "(chcp 65001>nul 2>nul || ver>nul) && call \"" + selected->setup + "\"" + options + " >nul && set"});
        if (result.code != 0)
            throw CmintError(ErrorCode::ToolFailed, "VS environment setup failed:\n" + result.output);
        for (const auto& line : split(result.output, '\n')) {
            const auto equal = line.find('=');
            if (equal == std::string::npos) continue;
            auto key = line.substr(0, equal);
            std::string upper = detail::upper_copy(key);
            if (upper == "PATH" || upper == "INCLUDE" || upper == "LIB" || upper == "LIBPATH")
                env[upper] = trim(line.substr(equal + 1));
        }
        if (!env.contains("INCLUDE") || !env.contains("LIB"))
            throw CmintError(ErrorCode::ToolFailed,
                             "Visual Studio environment did not contain INCLUDE and LIB");
#endif
    }
    if (!selected->ninja.empty()) {
        const auto old_path = env.value("PATH", environment("PATH"));
        env["PATH"] = fs::path(selected->ninja).parent_path().generic_string() +
            (host_os() == "Windows" ? ";" : ":") + old_path;
    }
    const auto dbg = discover_debugger(selected->family);
    if (!dbg.warning.empty()) {
        record_warning(dbg.warning);
        if (!is_json_mode()) std::cerr << "Warning: " << dbg.warning << '\n';
    }
    return {{"host", host_os()}, {"family", selected->family},
        {"compiler", selected->compiler}, {"architecture", selected->architecture},
        {"ninja", selected->ninja}, {"environment", env},
        {"vcpkgRoot", environment("VCPKG_ROOT")}, {"triplet", ""},
        {"buildType", "Debug"}, {"sanitizer", "none"}, {"lto", false}, {"launcher", ""},
        {"debugger", dbg.kind}, {"debuggerPath", dbg.path}};
}

void doctor(bool check_update) {
    std::cout << terminal::color(terminal::heading) << "cmint Environment Check"
              << terminal::color(terminal::reset) << '\n';
    std::cout << "Host: " << host_os() << " / " << host_arch() << '\n';
    std::cout << "cmint: " << CMINT_VERSION << '\n';
    if (check_update) {
        if (const auto latest = detail::query_latest_cmint_version()) {
            const int cmp = detail::compare_semver(CMINT_VERSION, *latest);
            if (cmp < 0)
                std::cout << terminal::color(terminal::warning) << terminal::icon_warn() << ' '
                          << terminal::color(terminal::reset)
                          << "Update available: " << CMINT_VERSION << " -> " << *latest
                          << " (run 'cmint upgrade')\n";
            else
                std::cout << terminal::color(terminal::success) << terminal::icon_ok() << ' '
                          << terminal::color(terminal::reset)
                          << "Up to date (latest: " << *latest << ")\n";
        } else {
            std::cout << terminal::color(terminal::muted) << terminal::icon_info() << ' '
                      << terminal::color(terminal::reset)
                      << "Update check: unavailable (network/curl unreachable)\n";
        }
    }
    for (const auto& name : {"cmake", "ninja", "git", "gdb", "lldb"}) {
        const auto program = find_program(name);
        const bool required = (std::string(name) == "cmake" || std::string(name) == "ninja");
        if (program.empty()) {
            std::cout << terminal::color(required ? terminal::error : terminal::muted)
                      << (required ? terminal::icon_err() : terminal::icon_info()) << ' '
                      << terminal::color(terminal::reset)
                      << name << ": not on PATH\n";
        } else {
            std::cout << terminal::color(terminal::success) << terminal::icon_ok() << ' '
                      << terminal::color(terminal::reset)
                      << name << ": " << program.string() << '\n';
            try {
                const auto result = run({program.string(), "--version"}, {}, {}, 10);
                if (result.code != 0) {
                    std::cout << "  " << terminal::color(terminal::warning)
                              << "(failed: exit " << result.code << ")"
                              << terminal::color(terminal::reset) << '\n';
                } else {
                    std::cout << "  " << terminal::color(terminal::muted)
                              << trim(result.output.substr(0, result.output.find('\n')))
                              << terminal::color(terminal::reset) << '\n';
                }
            } catch (const std::exception& err) {
                std::cout << "  " << terminal::color(terminal::warning)
                          << "(probe failed: " << err.what() << ")"
                          << terminal::color(terminal::reset) << '\n';
            }
        }
    }
    const auto lldb_dap = find_verified_lldb_dap();
    std::cout << terminal::color(lldb_dap.empty() ? terminal::muted : terminal::success)
              << (lldb_dap.empty() ? terminal::icon_info() : terminal::icon_ok()) << ' '
              << terminal::color(terminal::reset)
              << "lldb-dap: " << (lldb_dap.empty() ? "not found" : lldb_dap) << '\n';
    if (!lldb_dap.empty()) {
        try {
            const auto result = run({lldb_dap, "--version"}, {}, {}, 10);
            if (result.code != 0) {
                std::cout << "  (failed: exit " << result.code << ")\n";
            } else {
                std::cout << "  " << terminal::color(terminal::muted)
                          << trim(result.output.substr(0, result.output.find('\n')))
                          << terminal::color(terminal::reset) << '\n';
            }
        } catch (const std::exception& err) {
            std::cout << "  (probe failed: " << err.what() << ")\n";
        }
    }
    const auto dbg = discover_debugger();
    std::cout << terminal::color(dbg.warning.empty() ? terminal::success : terminal::warning)
              << (dbg.warning.empty() ? terminal::icon_ok() : terminal::icon_warn()) << ' '
              << terminal::color(terminal::reset)
              << "VS Code debugger: " << dbg.detail << '\n';
    if (!dbg.warning.empty()) {
        std::cout << "  " << terminal::color(terminal::warning) << "Warning: " << dbg.warning
                  << terminal::color(terminal::reset) << '\n';
    }
    const auto launcher = find_compiler_launcher();
    std::cout << terminal::color(launcher.empty() ? terminal::muted : terminal::success)
              << (launcher.empty() ? terminal::icon_info() : terminal::icon_ok()) << ' '
              << terminal::color(terminal::reset)
              << "launcher: " << (launcher.empty() ? "not on PATH (optional: ccache/sccache)" : launcher) << '\n';
    const auto root = environment("VCPKG_ROOT");
    std::cout << terminal::color(root.empty() ? terminal::muted : terminal::success)
              << (root.empty() ? terminal::icon_info() : terminal::icon_ok()) << ' '
              << terminal::color(terminal::reset)
              << "VCPKG_ROOT: " << (root.empty() ? "not set (optional without dependencies)" : root) << '\n'
              << std::flush;
    std::cout << '\n' << terminal::color(terminal::heading) << "Discovered Compilers"
              << terminal::color(terminal::reset) << '\n';
    for (const auto& tool : discover_toolchains())
        std::cout << terminal::color(terminal::accent) << '[' << tool.id << ']'
                  << terminal::color(terminal::reset) << ' ' << tool.family << ' ' << tool.architecture
                  << "\n  " << tool.compiler
                  << "\n  " << terminal::color(terminal::muted) << tool.version << terminal::color(terminal::reset)
                  << "\n  Ninja: " << (tool.ninja.empty() ? "missing; install Ninja" : tool.ninja) << '\n';
    std::cout << terminal::color(terminal::muted)
              << "Compiler discovery is not a compatibility guarantee; configure/build verifies SDKs and C++ support."
              << terminal::color(terminal::reset) << '\n';
}
} // namespace cmint
