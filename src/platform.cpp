#include "cmint/scaffold.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <regex>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace cmint {
std::string environment(const std::string& name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name.c_str()) != 0)
        throw std::runtime_error("Cannot read environment variable: " + name);
    std::string result = value ? value : "";
    std::free(value);
    return result;
#else
    const auto* value = std::getenv(name.c_str());
    return value ? value : "";
#endif
}

std::string host_os() {
#ifdef _WIN32
    return "Windows";
#elif defined(__APPLE__)
    return "Darwin";
#else
    return "Linux";
#endif
}

std::string host_arch() {
#ifdef _WIN32
    USHORT process_machine = 0, native_machine = 0;
    if (!IsWow64Process2(GetCurrentProcess(), &process_machine, &native_machine))
        throw std::runtime_error("Cannot detect native Windows architecture");
    if (native_machine == IMAGE_FILE_MACHINE_ARM64) return "arm64";
    if (native_machine == IMAGE_FILE_MACHINE_AMD64) return "x64";
    if (native_machine == IMAGE_FILE_MACHINE_I386) return "x86";
    throw std::runtime_error("Unsupported native Windows architecture");
#elif defined(__aarch64__)
    return "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#else
    return "x86";
#endif
}

#ifdef _WIN32
namespace {
std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
    if (!size) throw std::runtime_error("Invalid UTF-8 argument");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::wstring quote(const std::string& argument) {
    std::wstring result = L"\"";
    unsigned slashes = 0;
    for (wchar_t ch : wide(argument)) {
        if (ch == L'\\') {
            ++slashes;
        } else {
            result.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
            result += ch;
            slashes = 0;
        }
    }
    result.append(2 * slashes, L'\\');
    return result + L"\"";
}
}
#endif

ProcessResult run(const std::vector<std::string>& arguments, const fs::path& cwd) {
    if (arguments.empty()) throw std::runtime_error("Empty process command");
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0))
        throw std::runtime_error("CreatePipe failed");
    if (!SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(reader); CloseHandle(writer);
        throw std::runtime_error("SetHandleInformation failed");
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writer;
    startup.hStdError = writer;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring command;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        if (!command.empty()) command += L' ';
        const bool shell = fs::path(arguments.front()).filename() == "cmd.exe";
        const bool shell_switch = shell &&
            (arguments[i] == "/d" || arguments[i] == "/s" || arguments[i] == "/c");
        const bool shell_tail = shell && i > 0 && arguments[i - 1] == "/c";
        command += shell_switch ? wide(arguments[i]) :
            shell_tail ? L"\"" + wide(arguments[i]) + L"\"" : quote(arguments[i]);
    }
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : directory.c_str(), &startup, &process);
    const auto error = GetLastError();
    CloseHandle(writer);
    if (!started) {
        CloseHandle(reader);
        throw std::runtime_error("Cannot launch " + arguments.front() +
                                 " (Windows error " + std::to_string(error) + ")");
    }
    std::string output;
    char buffer[8192];
    DWORD count = 0;
    while (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count)
        output.append(buffer, count);
    CloseHandle(reader);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {static_cast<int>(code), output};
#else
    int pipes[2];
    if (pipe(pipes) != 0) throw std::runtime_error(std::strerror(errno));
    const auto pid = fork();
    if (pid < 0) {
        close(pipes[0]); close(pipes[1]);
        throw std::runtime_error("fork failed");
    }
    if (pid == 0) {
        close(pipes[0]);
        if (dup2(pipes[1], STDOUT_FILENO) < 0 || dup2(pipes[1], STDERR_FILENO) < 0)
            _exit(126);
        close(pipes[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) {
            perror("chdir");
            _exit(126);
        }
        std::vector<char*> argv;
        for (const auto& arg : arguments) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        perror("execvp");
        _exit(127);
    }
    close(pipes[1]);
    std::string output;
    char buffer[8192];
    ssize_t count;
    while ((count = read(pipes[0], buffer, sizeof(buffer))) != 0) {
        if (count < 0) {
            if (errno == EINTR) continue;
            close(pipes[0]);
            int status;
            waitpid(pid, &status, 0);
            throw std::runtime_error("Cannot read child process output");
        }
        output.append(buffer, static_cast<std::size_t>(count));
    }
    close(pipes[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::runtime_error("waitpid failed");
    }
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), output};
#endif
}

fs::path find_program(const std::string& name) {
    for (const auto& directory : split(environment("PATH"), host_os() == "Windows" ? ';' : ':')) {
        if (directory.empty()) continue;
        auto candidate = fs::path(directory) / name;
        if (host_os() == "Windows" && candidate.extension().empty()) candidate += ".exe";
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec) && !ec) {
            const auto abs = fs::absolute(candidate, ec);
            return ec ? candidate : abs;
        }
    }
    return {};
}

std::string find_compiler_launcher() {
    for (const auto* name : {"ccache", "sccache"}) {
        const auto found = find_program(name);
        if (!found.empty()) {
            std::error_code ec;
            const auto canonical = fs::weakly_canonical(found, ec);
            return (ec ? found : canonical).generic_string();
        }
    }
    return {};
}

namespace {
bool is_compiler_wrapper(const fs::path& path) {
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return s;
    };
    const auto check = [&](const fs::path& candidate) {
        const auto name = lower(candidate.filename().string());
        return name == "ccache" || name == "ccache.exe" ||
               name == "sccache" || name == "sccache.exe" ||
               name == "distcc" || name == "icecc";
    };
    if (check(path)) return true;
    std::error_code ec;
    const auto resolved = fs::weakly_canonical(path, ec);
    return !ec && check(resolved);
}
}

std::vector<Toolchain> discover_toolchains() {
    std::vector<Toolchain> result;
    std::set<std::string> seen;
    const auto ninja = find_program("ninja").generic_string();
    auto add = [&](const fs::path& path, const std::string& family,
                   const std::string& architecture, const std::string& setup,
                   const std::string& ninja_path) {
        std::error_code file_ec;
        if (!fs::is_regular_file(path, file_ec) || file_ec || is_compiler_wrapper(path)) return;
        // Preserve symlink filename (e.g. clang++ -> clang-22) so Clang invokes its C++ driver.
        const auto normalized = fs::absolute(path).lexically_normal().generic_string();
        std::error_code ec;
        const auto canonical = fs::weakly_canonical(path, ec).generic_string();
        const auto dedup_key = (ec ? normalized : canonical) + "|" + path.filename().string();
        if (!seen.insert(dedup_key).second) return;
        const auto version = run({normalized, family == "msvc" ? "/Bv" : "--version"});
        // cl /Bv prints its version but returns nonzero without an input source.
        if (version.code != 0 && family != "msvc") {
            std::cerr << "Warning: skipping unusable compiler " << normalized << "\n"
                      << version.output << '\n';
            return;
        }
        auto first = trim(version.output.substr(0, version.output.find('\n')));
        auto first_lower = first;
        std::transform(first_lower.begin(), first_lower.end(), first_lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (first_lower.find("ccache") != std::string::npos ||
            first_lower.find("sccache") != std::string::npos)
            return;
        result.push_back({std::to_string(result.size() + 1), family, normalized, first,
                          architecture, setup, ninja_path});
    };

    if (host_os() == "Windows") {
        auto vswhere = fs::path(environment("ProgramFiles(x86)")) /
            "Microsoft Visual Studio/Installer/vswhere.exe";
        if (fs::exists(vswhere)) {
            auto installations = run({vswhere.string(), "-all", "-products", "*",
                "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-format", "json", "-utf8"});
            if (installations.code != 0) throw std::runtime_error(installations.output);
            for (const auto& installation : Json::parse(installations.output)) {
                const fs::path base = installation.at("installationPath").get<std::string>();
                const auto setup = (base / "Common7/Tools/VsDevCmd.bat").generic_string();
                auto bundled = base / "Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe";
                const auto selected_ninja = ninja.empty() && fs::exists(bundled)
                    ? bundled.generic_string() : ninja;
                const auto msvc = base / "VC/Tools/MSVC";
                if (fs::exists(msvc)) {
                    std::vector<fs::path> versions;
                    for (const auto& item : fs::directory_iterator(msvc))
                        if (item.is_directory()) versions.push_back(item.path());
                    std::sort(versions.rbegin(), versions.rend());
                    for (const auto& version : versions) {
                        const auto host = host_arch() == "arm64" ? "Hostarm64" : "Hostx64";
                        auto compiler = version / "bin" / host / host_arch() / "cl.exe";
                        if (!fs::exists(compiler))
                            compiler = version / "bin/Hostx64" / host_arch() / "cl.exe";
                        add(compiler, "msvc", host_arch(), setup, selected_ninja);
                    }
                }
                auto llvm = base / "VC/Tools/Llvm/x64/bin/clang-cl.exe";
                if (host_arch() == "arm64") llvm = base / "VC/Tools/Llvm/ARM64/bin/clang-cl.exe";
                add(llvm, "clang-cl", host_arch(), setup, selected_ninja);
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
        const std::regex compiler_name(R"((g\+\+|clang\+\+)(-[0-9]+)?)");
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
    if (tools.empty()) throw std::runtime_error(
        "No supported compiler found. Install VS C++ Build Tools, GCC or Clang; run cmint doctor.");
    const auto selected = id.empty() ? tools.begin() :
        std::find_if(tools.begin(), tools.end(), [&](const Toolchain& tool) { return tool.id == id; });
    if (selected == tools.end()) throw std::runtime_error("Unknown toolchain ID: " + id);
    Json env = Json::object();
    if (!selected->setup.empty()) {
#ifdef _WIN32
        if (selected->setup.find_first_of("\"%!\r\n") != std::string::npos)
            throw std::runtime_error("Unsupported shell characters in Visual Studio installation path");
        std::string options = " -no_logo -arch=" + selected->architecture +
            " -host_arch=" + host_arch();
        if (selected->family == "msvc") {
            const auto version = fs::path(selected->compiler).parent_path().parent_path()
                .parent_path().parent_path().filename().string();
            options += " -vcvars_ver=" + version;
        }
        // cmd.exe parses the /c tail itself, unlike a normal CRT argument list.
        auto result = run({environment("ComSpec").empty() ? "cmd.exe" : environment("ComSpec"),
            "/d", "/s", "/c", "call \"" + selected->setup + "\"" + options + " >nul && set"});
        if (result.code != 0) throw std::runtime_error("VS environment setup failed:\n" + result.output);
        for (const auto& line : split(result.output, '\n')) {
            const auto equal = line.find('=');
            if (equal == std::string::npos) continue;
            auto key = line.substr(0, equal);
            std::string upper = key;
            std::transform(upper.begin(), upper.end(), upper.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
            if (upper == "PATH" || upper == "INCLUDE" || upper == "LIB" || upper == "LIBPATH")
                env[upper] = trim(line.substr(equal + 1));
        }
        if (!env.contains("INCLUDE") || !env.contains("LIB"))
            throw std::runtime_error("Visual Studio environment did not contain INCLUDE and LIB");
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

namespace {
std::optional<std::string> query_latest_cmint_version() {
    const std::string url = "https://github.com/jacshuo/cmint/releases/latest";
    const auto curl = find_program("curl");
    if (!curl.empty()) {
        const auto res = run({curl.string(), "-fsSIL", "-o",
#ifdef _WIN32
                              "NUL",
#else
                              "/dev/null",
#endif
                              "-w", "%{url_effective}", url});
        if (res.code == 0) {
            auto eff = trim(res.output);
            const auto slash = eff.rfind('/');
            if (slash != std::string::npos) {
                auto tag = eff.substr(slash + 1);
                if (tag.starts_with('v')) tag.erase(0, 1);
                if (!tag.empty() && std::isdigit(static_cast<unsigned char>(tag.front())))
                    return tag;
            }
        }
    }
    return std::nullopt;
}

int compare_semver(const std::string& a, const std::string& b) {
    auto parse = [](const std::string& v) {
        std::vector<long long> parts;
        for (const auto& p : split(v, '.')) {
            try { parts.push_back(std::stoll(p)); } catch (...) { parts.push_back(0); }
        }
        while (parts.size() < 3) parts.push_back(0);
        return parts;
    };
    const auto pa = parse(a), pb = parse(b);
    for (std::size_t i = 0; i < 3; ++i) {
        if (pa[i] != pb[i]) return pa[i] < pb[i] ? -1 : 1;
    }
    return 0;
}
} // namespace

void doctor(bool check_update) {
    std::cout << "Host: " << host_os() << " / " << host_arch() << '\n';
    std::cout << "cmint: " << CMINT_VERSION << '\n';
    if (check_update) {
        if (const auto latest = query_latest_cmint_version()) {
            const int cmp = compare_semver(CMINT_VERSION, *latest);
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
            const auto result = run({program.string(), "--version"});
            std::cout << "  " << trim(result.output.substr(0, result.output.find('\n'))) << '\n';
        }
    }
    const auto launcher = find_compiler_launcher();
    std::cout << "launcher: " << (launcher.empty() ? "not on PATH (optional: ccache/sccache)" : launcher) << '\n';
    const auto root = environment("VCPKG_ROOT");
    std::cout << "VCPKG_ROOT: " << (root.empty() ? "not set (optional without dependencies)" : root) << '\n';
    for (const auto& tool : discover_toolchains())
        std::cout << '[' << tool.id << "] " << tool.family << " " << tool.architecture
                  << "\n  " << tool.compiler << "\n  " << tool.version
                  << "\n  Ninja: " << (tool.ninja.empty() ? "missing; install Ninja" : tool.ninja) << '\n';
    std::cout << "Compiler discovery is not a compatibility guarantee; configure/build verifies SDKs and C++ support.\n";
}

void upgrade_command(const std::string& requested_version, const std::string& install_dir,
                     bool check_only, bool yes, bool dry_run) {
    std::string target_version = requested_version;
    if (target_version.starts_with('v')) target_version.erase(0, 1);
    if (!target_version.empty() &&
        !std::regex_match(target_version, std::regex("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$"))) {
        throw std::runtime_error("Invalid version format (expected major.minor.patch): " + requested_version);
    }

    if (target_version.empty()) {
        const auto latest = query_latest_cmint_version();
        if (!latest)
            throw std::runtime_error("Could not query latest cmint release from GitHub. Pass --version <X.Y.Z> or check network.");
        target_version = *latest;
    }

    const int cmp = compare_semver(CMINT_VERSION, target_version);
    std::cout << "Current version: " << CMINT_VERSION << "\nTarget version:  " << target_version << '\n';
    if (check_only) {
        if (cmp < 0) std::cout << "Status: update available (run 'cmint upgrade' to install)\n";
        else if (cmp == 0) std::cout << "Status: already on latest version\n";
        else std::cout << "Status: local build is newer than target release\n";
        return;
    }

    std::string effective_dir = install_dir;
    if (effective_dir.empty() && !yes) {
#ifdef _WIN32
        const auto default_dir = environment("LOCALAPPDATA") + "\\cmint\\bin";
#else
        const auto default_dir = environment("HOME") + "/.local/bin";
#endif
        effective_dir = prompt("Install directory", default_dir);
    }

    if (!yes && !dry_run) {
        if (!confirm("Download and install cmint v" + target_version + " (with SHA-256 verification)", true))
            throw InputCancelled("Upgrade cancelled.");
    }

#ifdef _WIN32
    const std::string script_url = "https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1";
    std::string ps_cmd = "$env:CMINT_VERSION='" + target_version + "'; ";
    if (!effective_dir.empty()) ps_cmd += "$env:CMINT_INSTALL_DIR='" + effective_dir + "'; ";
    ps_cmd += "irm " + script_url + " | iex";
    if (dry_run) {
        std::cout << "[dry-run] pwsh -NoProfile -Command \"" << ps_cmd << "\"\n";
        return;
    }
    const auto shell = find_program("pwsh").empty() ? find_program("powershell") : find_program("pwsh");
    if (shell.empty()) throw std::runtime_error("PowerShell not found on PATH");
    const auto res = run({shell.string(), "-NoProfile", "-Command", ps_cmd});
    std::cout << res.output;
    if (res.code != 0) throw std::runtime_error("Upgrade failed with exit code " + std::to_string(res.code));
#else
    const std::string script_url = "https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh";
    std::string sh_cmd = "CMINT_VERSION='" + target_version + "' ";
    if (!effective_dir.empty()) sh_cmd += "CMINT_INSTALL_DIR='" + effective_dir + "' ";
    sh_cmd += "sh -c \"$(curl -fsSL " + script_url + ")\"";
    if (dry_run) {
        std::cout << "[dry-run] " << sh_cmd << '\n';
        return;
    }
    const auto res = run({"/bin/sh", "-c", sh_cmd});
    std::cout << res.output;
    if (res.code != 0) throw std::runtime_error("Upgrade failed with exit code " + std::to_string(res.code));
#endif
}
}
