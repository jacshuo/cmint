#include "cmint/scaffold.hpp"
#include "internal.hpp"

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
} // namespace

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
    return {{"host", host_os()}, {"family", selected->family},
        {"compiler", selected->compiler}, {"architecture", selected->architecture},
        {"ninja", selected->ninja}, {"environment", env},
        {"vcpkgRoot", environment("VCPKG_ROOT")}, {"triplet", ""},
        {"buildType", "Debug"}, {"sanitizer", "none"}, {"lto", false}, {"launcher", ""}};
}

void doctor(bool check_update) {
    std::cout << "Host: " << host_os() << " / " << host_arch() << '\n';
    std::cout << "cmint: " << CMINT_VERSION << '\n';
    if (check_update) {
        if (const auto latest = detail::query_latest_cmint_version()) {
            const int cmp = detail::compare_semver(CMINT_VERSION, *latest);
            if (cmp < 0)
                std::cout << "Update available: " << CMINT_VERSION << " -> " << *latest
                          << " (run 'cmint upgrade')\n";
            else
                std::cout << "Up to date (latest: " << *latest << ")\n";
        } else {
            std::cout << "Update check: unavailable (network/curl unreachable)\n";
        }
    }
    for (const auto& name : {"cmake", "ninja", "git", "gdb", "lldb"}) {
        const auto program = find_program(name);
        std::cout << name << ": " << (program.empty() ? "not on PATH" : program.string()) << '\n';
        if (!program.empty()) {
            try {
                const auto result = run({program.string(), "--version"}, {}, {}, 10);
                if (result.code != 0) {
                    std::cout << "  (failed: exit " << result.code << ")\n";
                } else {
                    std::cout << "  " << trim(result.output.substr(0, result.output.find('\n'))) << '\n';
                }
            } catch (const std::exception& err) {
                std::cout << "  (probe failed: " << err.what() << ")\n";
            }
        }
    }
    const auto launcher = find_compiler_launcher();
    std::cout << "launcher: " << (launcher.empty() ? "not on PATH (optional: ccache/sccache)" : launcher) << '\n';
    const auto root = environment("VCPKG_ROOT");
    std::cout << "VCPKG_ROOT: " << (root.empty() ? "not set (optional without dependencies)" : root) << '\n'
              << std::flush;
    for (const auto& tool : discover_toolchains())
        std::cout << '[' << tool.id << "] " << tool.family << " " << tool.architecture
                  << "\n  " << tool.compiler << "\n  " << tool.version
                  << "\n  Ninja: " << (tool.ninja.empty() ? "missing; install Ninja" : tool.ninja) << '\n';
    std::cout << "Compiler discovery is not a compatibility guarantee; configure/build verifies SDKs and C++ support.\n";
}
} // namespace cmint
