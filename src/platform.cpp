#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>
#include <regex>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#endif

namespace cmint {
std::string environment(const std::string& name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name.c_str()) != 0)
        throw CmintError(ErrorCode::IoError, "Cannot read environment variable: " + name);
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
        throw CmintError(ErrorCode::InternalError, "Cannot detect native Windows architecture");
    if (native_machine == IMAGE_FILE_MACHINE_ARM64) return "arm64";
    if (native_machine == IMAGE_FILE_MACHINE_AMD64) return "x64";
    if (native_machine == IMAGE_FILE_MACHINE_I386) return "x86";
    throw CmintError(ErrorCode::InternalError, "Unsupported native Windows architecture");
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
    if (!size) throw CmintError(ErrorCode::ValidationError, "Invalid UTF-8 argument");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::string narrow_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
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

std::wstring build_windows_command_line(const std::vector<std::string>& arguments) {
    std::wstring command;
    const bool shell = detail::to_lower_copy(fs::path(arguments.front()).filename().string()) == "cmd.exe";
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        if (!command.empty()) command += L' ';
        const auto arg_lower = detail::to_lower_copy(arguments[i]);
        const bool shell_switch = shell &&
            (arg_lower == "/d" || arg_lower == "/s" || arg_lower == "/c");
        const bool shell_tail = shell && i > 0 && detail::to_lower_copy(arguments[i - 1]) == "/c";
        command += shell_switch ? wide(arguments[i]) :
            shell_tail ? L"\"" + wide(arguments[i]) + L"\"" : quote(arguments[i]);
    }
    return command;
}

std::vector<wchar_t> build_windows_env_block(const std::map<std::string, std::string>& overrides) {
    if (overrides.empty()) return {};
    std::vector<std::pair<std::string, std::wstring>> entries;
    if (LPWCH raw = GetEnvironmentStringsW()) {
        struct FreeEnv {
            LPWCH ptr;
            ~FreeEnv() { FreeEnvironmentStringsW(ptr); }
        } guard{raw};
        for (const wchar_t* p = raw; *p != L'\0';) {
            const std::wstring item(p);
            p += item.size() + 1;
            const auto eq = item.find(L'=', item.starts_with(L'=') ? 1 : 0);
            const std::string key_lower = eq == std::wstring::npos
                ? detail::to_lower_copy(narrow_utf8(item))
                : detail::to_lower_copy(narrow_utf8(item.substr(0, eq)));
            entries.emplace_back(key_lower, item);
        }
    }
    for (const auto& [k, v] : overrides) {
        const auto key_lower = detail::to_lower_copy(k);
        const std::wstring pair = wide(k) + L"=" + wide(v);
        auto it = std::find_if(entries.begin(), entries.end(),
                               [&](const auto& e) { return e.first == key_lower; });
        if (it != entries.end()) it->second = pair;
        else entries.emplace_back(key_lower, pair);
    }
    // CreateProcessW requires Unicode environment blocks sorted case-insensitively by variable name.
    auto extract_env_key = [](const std::wstring& item) {
        const auto eq = item.find(L'=', item.starts_with(L'=') ? 1 : 0);
        return eq == std::wstring::npos ? item : item.substr(0, eq);
    };
    std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
        const auto ka = extract_env_key(a.second);
        const auto kb = extract_env_key(b.second);
        return CompareStringOrdinal(ka.data(), static_cast<int>(ka.size()),
                                    kb.data(), static_cast<int>(kb.size()), TRUE) == CSTR_LESS_THAN;
    });
    std::vector<wchar_t> block;
    for (const auto& [_, item] : entries) {
        block.insert(block.end(), item.begin(), item.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}
}
#else
#ifndef __APPLE__
extern "C" char** environ;
#endif
namespace {
char** current_environ() {
#ifdef __APPLE__
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

std::vector<std::string> build_posix_env_strings(const std::map<std::string, std::string>& overrides) {
    std::vector<std::string> entries;
    if (char** env = current_environ()) {
        for (char** p = env; *p != nullptr; ++p) {
            std::string item(*p);
            const auto eq = item.find('=');
            const std::string key = eq == std::string::npos ? item : item.substr(0, eq);
            if (!overrides.contains(key)) entries.push_back(std::move(item));
        }
    }
    for (const auto& [k, v] : overrides) {
        entries.push_back(k + "=" + v);
    }
    return entries;
}
}
#endif

ProcessResult run(const std::vector<std::string>& arguments, const fs::path& cwd,
                  const std::map<std::string, std::string>& env_overrides) {
    if (arguments.empty()) throw CmintError(ErrorCode::InternalError, "Empty process command");
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0))
        throw CmintError(ErrorCode::IoError, "CreatePipe failed");
    if (!SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(reader); CloseHandle(writer);
        throw CmintError(ErrorCode::IoError, "SetHandleInformation failed");
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writer;
    startup.hStdError = writer;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring command = build_windows_command_line(arguments);
    auto env_block = build_windows_env_block(env_overrides);
    DWORD creation_flags = CREATE_NO_WINDOW | (env_block.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT);
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        creation_flags, env_block.empty() ? nullptr : env_block.data(),
        cwd.empty() ? nullptr : directory.c_str(), &startup, &process);
    const auto error = GetLastError();
    CloseHandle(writer);
    if (!started) {
        CloseHandle(reader);
        throw CmintError(ErrorCode::ToolFailed, "Cannot launch " + arguments.front() +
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
    std::string resolved_exec = arguments.front();
    if (!env_overrides.empty() && resolved_exec.find('/') == std::string::npos) {
        const auto found = find_program(resolved_exec);
        if (!found.empty()) resolved_exec = found.string();
    }
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (const auto& arg : arguments) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    std::vector<std::string> env_strings;
    std::vector<char*> envp;
    if (!env_overrides.empty()) {
        env_strings = build_posix_env_strings(env_overrides);
        envp.reserve(env_strings.size() + 1);
        for (auto& s : env_strings) envp.push_back(s.data());
        envp.push_back(nullptr);
    }
    const std::string cwd_str = cwd.empty() ? std::string() : cwd.string();

    int pipes[2];
    if (pipe(pipes) != 0) throw CmintError(ErrorCode::IoError, std::strerror(errno));
    const auto pid = fork();
    if (pid < 0) {
        close(pipes[0]); close(pipes[1]);
        throw CmintError(ErrorCode::IoError, "fork failed");
    }
    if (pid == 0) {
        close(pipes[0]);
        if (pipes[1] != STDOUT_FILENO && dup2(pipes[1], STDOUT_FILENO) < 0) _exit(126);
        if (pipes[1] != STDERR_FILENO && dup2(pipes[1], STDERR_FILENO) < 0) _exit(126);
        if (pipes[1] != STDOUT_FILENO && pipes[1] != STDERR_FILENO) close(pipes[1]);
        if (!cwd_str.empty() && chdir(cwd_str.c_str()) != 0) {
            perror("chdir");
            _exit(126);
        }
        if (!env_overrides.empty()) {
            execve(resolved_exec.c_str(), argv.data(), envp.data());
        } else {
            execvp(argv[0], argv.data());
        }
        perror("exec");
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
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            throw CmintError(ErrorCode::IoError, "Cannot read child process output");
        }
        output.append(buffer, static_cast<std::size_t>(count));
    }
    close(pipes[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw CmintError(ErrorCode::IoError, "waitpid failed");
    }
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), output};
#endif
}

int run_passthrough(const std::vector<std::string>& arguments, const fs::path& cwd) {
    if (arguments.empty()) throw CmintError(ErrorCode::InternalError, "Empty process command");
    std::cout << std::flush;
    std::cerr << std::flush;
#ifdef _WIN32
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    std::wstring command = build_windows_command_line(arguments);
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        0, nullptr, cwd.empty() ? nullptr : directory.c_str(), &startup, &process);
    if (!started) {
        const auto error = GetLastError();
        throw CmintError(ErrorCode::ToolFailed, "Cannot launch " + arguments.front() +
                                                " (Windows error " + std::to_string(error) + ")");
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
#else
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (const auto& arg : arguments) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    const std::string cwd_str = cwd.empty() ? std::string() : cwd.string();

    const auto pid = fork();
    if (pid < 0) throw CmintError(ErrorCode::IoError, "fork failed");
    if (pid == 0) {
        if (!cwd_str.empty() && chdir(cwd_str.c_str()) != 0) {
            perror("chdir");
            _exit(126);
        }
        execvp(argv[0], argv.data());
        perror("execvp");
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw CmintError(ErrorCode::IoError, "waitpid failed");
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

fs::path find_program(const std::string& name) {
    if (name.empty()) return {};
    std::vector<std::string> win_exts;
    if (host_os() == "Windows" && fs::path(name).extension().empty()) {
        const auto pathext = environment("PATHEXT");
        for (const auto& ext : split(pathext.empty() ? ".EXE;.CMD;.BAT" : pathext, ';')) {
            if (!ext.empty()) win_exts.push_back(detail::to_lower_copy(ext));
        }
        if (win_exts.empty()) win_exts = {".exe", ".cmd", ".bat"};
    }
    for (auto directory : split(environment("PATH"), host_os() == "Windows" ? ';' : ':')) {
        if (directory.size() >= 2 && directory.front() == '"' && directory.back() == '"') {
            directory = directory.substr(1, directory.size() - 2);
        }
        if (directory.empty()) continue;
        std::vector<fs::path> candidates;
        const auto base = fs::path(directory) / name;
        if (host_os() == "Windows" && !win_exts.empty()) {
            for (const auto& ext : win_exts) {
                auto c = base;
                c += ext;
                candidates.push_back(std::move(c));
            }
            candidates.push_back(base);
        } else {
            candidates.push_back(base);
        }
        for (const auto& candidate : candidates) {
            std::error_code ec;
            if (!fs::is_regular_file(candidate, ec) || ec) continue;
#ifndef _WIN32
            if (::access(candidate.c_str(), X_OK) != 0) continue;
#endif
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

const std::regex& strict_semver_regex() {
    static const std::regex re("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$");
    return re;
}
}

std::vector<Toolchain> discover_toolchains() {
    std::vector<Toolchain> result;
    std::set<std::string> seen;
    const auto ninja = find_program("ninja").generic_string();
    auto add = [&](const fs::path& path, const std::string& family,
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
        if (!seen.insert(dedup_key).second) return;
        ProcessResult version{};
        try {
            version = run({normalized, family == "msvc" ? "/Bv" : "--version"});
        } catch (const std::exception& err) {
            std::cerr << "Warning: skipping unusable compiler " << normalized << "\n"
                      << err.what() << '\n';
            return;
        }
        // cl /Bv prints its version but returns nonzero without an input source.
        if ((version.code != 0 && family != "msvc") || trim(version.output).empty()) {
            std::cerr << "Warning: skipping unusable compiler " << normalized << "\n"
                      << version.output << '\n';
            return;
        }
        auto first = trim(version.output.substr(0, version.output.find('\n')));
        const auto first_lower = detail::to_lower_copy(first);
        if (first_lower.find("ccache") != std::string::npos ||
            first_lower.find("sccache") != std::string::npos)
            return;
        result.push_back({std::to_string(result.size() + 1), family, normalized, first,
                          architecture, setup, ninja_path});
    };

    if (host_os() == "Windows") {
        const auto prog_x86 = environment("ProgramFiles(x86)");
        std::error_code vs_ec;
        if (!prog_x86.empty()) {
            auto vswhere = fs::path(prog_x86) / "Microsoft Visual Studio/Installer/vswhere.exe";
            if (fs::is_regular_file(vswhere, vs_ec) && !vs_ec) {
                auto installations = run({vswhere.string(), "-all", "-products", "*",
                    "-requiresAny", "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "Microsoft.VisualStudio.Component.VC.Tools.ARM64",
                    "-format", "json", "-utf8"});
                if (installations.code != 0) throw CmintError(ErrorCode::ToolFailed, installations.output);
                for (const auto& installation : Json::parse(installations.output)) {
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
        // cmd.exe parses the /c tail itself, unlike a normal CRT argument list.
        auto result = run({environment("ComSpec").empty() ? "cmd.exe" : environment("ComSpec"),
            "/d", "/s", "/c", "call \"" + selected->setup + "\"" + options + " >nul && set"});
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

namespace {
std::optional<std::string> query_latest_cmint_version() {
    const std::string url = "https://github.com/jacshuo/cmint/releases/latest";
    const auto curl = find_program("curl");
    if (!curl.empty()) {
        const auto res = run({curl.string(), "-fsSIL",
                              "--connect-timeout", "10", "--max-time", "20", "-o",
#ifdef _WIN32
                              "NUL",
#else
                              "/dev/null",
#endif
                              "-w", "%{url_effective}", url});
        if (res.code == 0) {
            const auto eff = trim(res.output);
            const std::string expected_prefix = "https://github.com/jacshuo/cmint/releases/tag/v";
            if (eff.starts_with(expected_prefix)) {
                auto tag = eff.substr(expected_prefix.size());
                const auto q = tag.find_first_of("?#/");
                if (q != std::string::npos) tag.resize(q);
                if (std::regex_match(tag, strict_semver_regex())) return tag;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::array<long long, 3>> parse_strict_semver(const std::string& v) {
    if (!std::regex_match(v, strict_semver_regex())) return std::nullopt;
    std::array<long long, 3> parts{0, 0, 0};
    std::size_t idx = 0, pos = 0;
    while (idx < 3 && pos <= v.size()) {
        const auto dot = v.find('.', pos);
        const auto end = dot == std::string::npos ? v.size() : dot;
        long long val = 0;
        const auto [ptr, ec] = std::from_chars(v.data() + pos, v.data() + end, val);
        if (ec != std::errc{} || ptr != v.data() + end) return std::nullopt;
        parts[idx++] = val;
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    return idx == 3 ? std::optional(parts) : std::nullopt;
}

int compare_semver(const std::string& a, const std::string& b) {
    const auto pa = parse_strict_semver(a);
    const auto pb = parse_strict_semver(b);
    if (!pa || !pb) throw CmintError(ErrorCode::ValidationError, "Invalid semantic version comparison");
    for (std::size_t i = 0; i < 3; ++i) {
        if ((*pa)[i] != (*pb)[i]) return (*pa)[i] < (*pb)[i] ? -1 : 1;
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

UpgradeResult upgrade_command(const std::string& requested_version, const std::string& install_dir,
                              bool check_only, bool yes, bool dry_run) {
    std::string target_version = requested_version;
    if (target_version.starts_with('v')) target_version.erase(0, 1);
    if (!target_version.empty() && !std::regex_match(target_version, strict_semver_regex())) {
        throw CmintError(ErrorCode::ValidationError,
                         "Invalid version format (expected major.minor.patch): " + requested_version);
    }

    if (target_version.empty()) {
        const auto latest = query_latest_cmint_version();
        if (!latest)
            throw CmintError(ErrorCode::ToolFailed,
                             "Could not query latest cmint release from GitHub. Pass --version <X.Y.Z> or check network.");
        target_version = *latest;
    }
    if (!std::regex_match(target_version, strict_semver_regex())) {
        throw CmintError(ErrorCode::ToolFailed,
                         "Resolved release version is not a valid major.minor.patch tag: " + target_version);
    }

    const int cmp = compare_semver(CMINT_VERSION, target_version);
    UpgradeResult summary{CMINT_VERSION, target_version, cmp < 0};
    std::cout << "Current version: " << CMINT_VERSION << "\nTarget version:  " << target_version << '\n';
    if (check_only) {
        if (cmp < 0) std::cout << "Status: update available (run 'cmint upgrade' to install)\n";
        else if (cmp == 0) std::cout << "Status: already on latest version\n";
        else std::cout << "Status: local build is newer than target release\n";
        return summary;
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

    std::map<std::string, std::string> env_overrides{{"CMINT_VERSION", target_version}};
    if (!effective_dir.empty()) env_overrides["CMINT_INSTALL_DIR"] = effective_dir;

#ifdef _WIN32
    const std::string main_url = "https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1";
    const std::string tag_url = target_version == "1.4.0"
        ? main_url
        : ("https://raw.githubusercontent.com/jacshuo/cmint/v" + target_version + "/scripts/install.ps1");
    if (dry_run) {
        std::cout << "[dry-run] upgrade cmint to v" << target_version
                  << (effective_dir.empty() ? "" : " in " + effective_dir)
                  << " via " << tag_url << '\n';
        return summary;
    }
    const auto pwsh = find_program("pwsh");
    const auto shell = pwsh.empty() ? find_program("powershell") : pwsh;
    if (shell.empty()) throw CmintError(ErrorCode::ToolFailed, "PowerShell not found on PATH");
    // Constant script with zero user-string interpolation; parameters pass strictly via environment block.
    const std::string ps_cmd =
        "$ErrorActionPreference = 'Stop'; "
        "$ProgressPreference = 'SilentlyContinue'; "
        "[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12; "
        "$ver = $env:CMINT_VERSION; "
        "$mainUrl = 'https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1'; "
        "$tagUrl = if ($ver -eq '1.4.0') { $mainUrl } else { \"https://raw.githubusercontent.com/jacshuo/cmint/v$ver/scripts/install.ps1\" }; "
        "try { $script = [string](Invoke-RestMethod -Uri $tagUrl -Headers @{ 'User-Agent' = 'cmint-upgrader' }) } "
        "catch { $script = [string](Invoke-RestMethod -Uri $mainUrl -Headers @{ 'User-Agent' = 'cmint-upgrader' }) }; "
        "if ([string]::IsNullOrWhiteSpace($script)) { throw 'Empty installer script response' }; "
        "& ([scriptblock]::Create($script)); "
        "exit 0";
    const auto res = run({shell.string(), "-NoProfile", "-Command", ps_cmd}, {}, env_overrides);
    std::cout << res.output;
    if (res.code != 0)
        throw CmintError(ErrorCode::ToolFailed, "Upgrade failed with exit code " + std::to_string(res.code));
#else
    const std::string main_url = "https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh";
    const std::string tag_url = target_version == "1.4.0"
        ? main_url
        : ("https://raw.githubusercontent.com/jacshuo/cmint/v" + target_version + "/scripts/install.sh");
    if (dry_run) {
        std::cout << "[dry-run] upgrade cmint to v" << target_version
                  << (effective_dir.empty() ? "" : " in " + effective_dir)
                  << " via " << tag_url << '\n';
        return summary;
    }
    const auto curl = find_program("curl");
    if (curl.empty()) throw CmintError(ErrorCode::ToolFailed, "curl not found on PATH");

    std::error_code tmp_ec;
    auto tmp_dir = fs::temp_directory_path(tmp_ec);
    if (tmp_ec || tmp_dir.empty()) tmp_dir = "/tmp";
    std::string tmpl = (tmp_dir / "cmint-upgrade-XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    const int fd = ::mkstemp(buf.data());
    if (fd < 0) throw CmintError(ErrorCode::IoError, "Cannot create temporary installer file");
    ::close(fd);
    const fs::path script_file(buf.data());
    struct TempGuard {
        fs::path path;
        ~TempGuard() {
            std::error_code ec;
            fs::remove(path, ec);
        }
    } guard{script_file};

    auto dl = run({curl.string(), "-fsSL", "--connect-timeout", "10", "--max-time", "60",
                   "-o", script_file.string(), tag_url});
    if (dl.code != 0 && tag_url != main_url) {
        dl = run({curl.string(), "-fsSL", "--connect-timeout", "10", "--max-time", "60",
                  "-o", script_file.string(), main_url});
    }
    std::error_code sz_ec;
    if (dl.code != 0 || fs::file_size(script_file, sz_ec) == 0 || sz_ec) {
        throw CmintError(ErrorCode::ToolFailed,
                         "Failed to download cmint installer script" +
                         (dl.output.empty() ? "" : ":\n" + dl.output));
    }
    const auto res = run({"/bin/sh", script_file.string()}, {}, env_overrides);
    std::cout << res.output;
    if (res.code != 0)
        throw CmintError(ErrorCode::ToolFailed, "Upgrade failed with exit code " + std::to_string(res.code));
#endif
    return summary;
}
}
