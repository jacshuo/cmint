#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <set>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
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

namespace detail {
fs::path current_executable_path() {
#ifdef _WIN32
    std::vector<wchar_t> buf(1024, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size() - 1) return fs::path(std::wstring(buf.data(), n));
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2, L'\0');
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size == 0) return {};
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    return fs::path(buf.c_str());
#else
    std::vector<char> buf(4096, '\0');
    for (;;) {
        const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size());
        if (n < 0) return {};
        if (static_cast<std::size_t>(n) < buf.size()) {
            return fs::path(std::string(buf.data(), static_cast<std::size_t>(n)));
        }
        if (buf.size() >= 65536) return {};
        buf.resize(buf.size() * 2, '\0');
    }
#endif
}

std::string expand_user_path(const std::string& raw) {
    const std::string trimmed = trim(raw);
    if (trimmed.empty() || trimmed.front() != '~') return trimmed;
    if (trimmed.size() > 1 && trimmed[1] != '/' && trimmed[1] != '\\') return trimmed;
    std::string home = environment("HOME");
    if (home.empty()) home = environment("USERPROFILE");
    if (home.empty()) return trimmed;
    if (trimmed.size() == 1) return home;
    return home + trimmed.substr(1);
}
} // namespace detail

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
} // namespace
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
} // namespace
#endif

ProcessResult run(const std::vector<std::string>& arguments, const fs::path& cwd,
                  const std::map<std::string, std::string>& env_overrides,
                  int timeout_seconds) {
    if (arguments.empty()) throw CmintError(ErrorCode::InternalError, "Empty process command");
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0))
        throw CmintError(ErrorCode::IoError, "CreatePipe failed");
    if (!SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(reader);
        CloseHandle(writer);
        throw CmintError(ErrorCode::IoError, "SetHandleInformation failed");
    }

    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOEXW startup_ex{};
    startup_ex.StartupInfo.cb = sizeof(STARTUPINFOW);
    startup_ex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup_ex.StartupInfo.hStdOutput = writer;
    startup_ex.StartupInfo.hStdError = writer;
    startup_ex.StartupInfo.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : nullptr;

    std::vector<HANDLE> inherit_handles{writer};
    if (nul_in != INVALID_HANDLE_VALUE && nul_in != nullptr) {
        inherit_handles.push_back(nul_in);
    }

    std::vector<unsigned char> attr_storage;
    struct AttrListGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list{nullptr};
        ~AttrListGuard() {
            if (list) DeleteProcThreadAttributeList(list);
        }
    } attr_guard;

    DWORD creation_flags = CREATE_NO_WINDOW | (env_overrides.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT);
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    if (attr_size > 0) {
        attr_storage.resize(attr_size);
        auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
        if (InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
            attr_guard.list = attr_list;
            if (UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          inherit_handles.data(),
                                          inherit_handles.size() * sizeof(HANDLE), nullptr, nullptr)) {
                startup_ex.StartupInfo.cb = sizeof(STARTUPINFOEXW);
                startup_ex.lpAttributeList = attr_list;
                creation_flags |= EXTENDED_STARTUPINFO_PRESENT;
            }
        }
    }

    std::wstring command = build_windows_command_line(arguments);
    auto env_block = build_windows_env_block(env_overrides);
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    const bool started = CreateProcessW(
        nullptr, command.data(), nullptr, nullptr, TRUE, creation_flags,
        env_block.empty() ? nullptr : env_block.data(),
        cwd.empty() ? nullptr : directory.c_str(),
        &startup_ex.StartupInfo, &process);
    const auto error = GetLastError();
    CloseHandle(writer);
    if (nul_in != INVALID_HANDLE_VALUE && nul_in != nullptr) CloseHandle(nul_in);
    if (!started) {
        CloseHandle(reader);
        throw CmintError(ErrorCode::ToolFailed, "Cannot launch " + arguments.front() +
                                                " (Windows error " + std::to_string(error) + ")");
    }

    std::string output;
    char buffer[8192];
    if (timeout_seconds > 0) {
        const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeout_seconds) * 1000ULL;
        for (;;) {
            DWORD avail = 0;
            if (PeekNamedPipe(reader, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD count = 0;
                if (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count > 0) {
                    output.append(buffer, count);
                    continue;
                }
            }
            const DWORD wait_rc = WaitForSingleObject(process.hProcess, 50);
            if (wait_rc == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD post_avail = 0;
                    if (!PeekNamedPipe(reader, nullptr, 0, nullptr, &post_avail, nullptr) || post_avail == 0) break;
                    DWORD count = 0;
                    if (!ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) || count == 0) break;
                    output.append(buffer, count);
                }
                break;
            }
            if (GetTickCount64() >= deadline) {
                TerminateProcess(process.hProcess, 1);
                WaitForSingleObject(process.hProcess, 2000);
                CloseHandle(reader);
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                throw CmintError(ErrorCode::ToolFailed,
                                 "Process timed out after " + std::to_string(timeout_seconds) + "s: " +
                                     arguments.front());
            }
        }
    } else {
        DWORD count = 0;
        while (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count)
            output.append(buffer, count);
    }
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
        close(pipes[0]);
        close(pipes[1]);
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
    if (timeout_seconds > 0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                ::kill(pid, SIGKILL);
                close(pipes[0]);
                int status = 0;
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                throw CmintError(ErrorCode::ToolFailed,
                                 "Process timed out after " + std::to_string(timeout_seconds) + "s: " +
                                     arguments.front());
            }
            const auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            struct pollfd pfd{pipes[0], POLLIN, 0};
            const int rc = ::poll(&pfd, 1, static_cast<int>(std::min<long long>(remaining_ms, 1000LL)));
            if (rc < 0) {
                if (errno == EINTR) continue;
                close(pipes[0]);
                int status = 0;
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                throw CmintError(ErrorCode::IoError, "Cannot poll child process output");
            }
            if (rc == 0) continue;
            const ssize_t count = read(pipes[0], buffer, sizeof(buffer));
            if (count == 0) break;
            if (count < 0) {
                if (errno == EINTR) continue;
                close(pipes[0]);
                int status = 0;
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                throw CmintError(ErrorCode::IoError, "Cannot read child process output");
            }
            output.append(buffer, static_cast<std::size_t>(count));
        }
    } else {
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
    }
    close(pipes[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw CmintError(ErrorCode::IoError, "waitpid failed");
    }
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), output};
#endif
}

ProcessResult run_streaming(const std::vector<std::string>& arguments, const fs::path& cwd,
                            const std::map<std::string, std::string>& env_overrides,
                            const std::function<void(std::string_view)>& on_line) {
    if (arguments.empty()) throw CmintError(ErrorCode::InternalError, "Empty process command");
    std::string output;
    std::string pending;
    auto emit_chunk = [&](const char* data, std::size_t n) {
        output.append(data, n);
        if (!on_line) return;
        pending.append(data, n);
        std::size_t start = 0;
        for (std::size_t i = 0; i < pending.size(); ++i) {
            if (pending[i] == '\n' || pending[i] == '\r') {
                if (i > start) {
                    on_line(std::string_view(pending.data() + start, i - start));
                }
                start = i + 1;
            }
        }
        if (start > 0) pending.erase(0, start);
    };
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0))
        throw CmintError(ErrorCode::IoError, "CreatePipe failed");
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = writer;
    startup.hStdError = writer;

    std::wstring command = build_windows_command_line(arguments);
    auto env_block = build_windows_env_block(env_overrides);
    const DWORD creation_flags = env_block.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT;
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    const bool started = CreateProcessW(
        nullptr, command.data(), nullptr, nullptr, TRUE, creation_flags,
        env_block.empty() ? nullptr : env_block.data(),
        cwd.empty() ? nullptr : directory.c_str(), &startup, &process);
    const auto error = GetLastError();
    CloseHandle(writer);
    if (nul_in != INVALID_HANDLE_VALUE && nul_in != nullptr) CloseHandle(nul_in);
    if (!started) {
        CloseHandle(reader);
        throw CmintError(ErrorCode::ToolFailed, "Cannot launch " + arguments.front() +
                                                " (Windows error " + std::to_string(error) + ")");
    }
    char buffer[4096];
    DWORD count = 0;
    while (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count > 0) {
        emit_chunk(buffer, count);
    }
    if (on_line && !pending.empty()) on_line(pending);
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
        close(pipes[0]);
        close(pipes[1]);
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
    char buffer[4096];
    ssize_t count;
    while ((count = read(pipes[0], buffer, sizeof(buffer))) != 0) {
        if (count < 0) {
            if (errno == EINTR) continue;
            close(pipes[0]);
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            throw CmintError(ErrorCode::IoError, "Cannot read child process output");
        }
        emit_chunk(buffer, static_cast<std::size_t>(count));
    }
    if (on_line && !pending.empty()) on_line(pending);
    close(pipes[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw CmintError(ErrorCode::IoError, "waitpid failed");
    }
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), output};
#endif
}

int run_passthrough(const std::vector<std::string>& arguments, const fs::path& cwd,
                    const std::map<std::string, std::string>& env_overrides) {
    if (arguments.empty()) throw CmintError(ErrorCode::InternalError, "Empty process command");
    std::cout << std::flush;
    std::cerr << std::flush;
#ifdef _WIN32
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    std::wstring command = build_windows_command_line(arguments);
    auto env_block = build_windows_env_block(env_overrides);
    const DWORD creation_flags = env_block.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT;
    PROCESS_INFORMATION process{};
    const auto directory = cwd.wstring();
    struct ConsoleCtrlGuard {
        bool active{false};
        ConsoleCtrlGuard() { active = SetConsoleCtrlHandler(nullptr, TRUE) != 0; }
        ~ConsoleCtrlGuard() {
            if (active) SetConsoleCtrlHandler(nullptr, FALSE);
        }
    } ctrl_guard;
    const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        creation_flags, env_block.empty() ? nullptr : env_block.data(),
        cwd.empty() ? nullptr : directory.c_str(), &startup, &process);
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

    struct SigGuard {
        struct sigaction old_int{};
        struct sigaction old_quit{};
        bool has_int{false};
        bool has_quit{false};
        SigGuard() {
            struct sigaction ign{};
            ign.sa_handler = SIG_IGN;
            sigemptyset(&ign.sa_mask);
            has_int = (::sigaction(SIGINT, &ign, &old_int) == 0);
            has_quit = (::sigaction(SIGQUIT, &ign, &old_quit) == 0);
        }
        ~SigGuard() {
            if (has_int) ::sigaction(SIGINT, &old_int, nullptr);
            if (has_quit) ::sigaction(SIGQUIT, &old_quit, nullptr);
        }
    } sig_guard;

    const auto pid = fork();
    if (pid < 0) throw CmintError(ErrorCode::IoError, "fork failed");
    if (pid == 0) {
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        ::sigaction(SIGINT, &dfl, nullptr);
        ::sigaction(SIGQUIT, &dfl, nullptr);
        if (!cwd_str.empty() && chdir(cwd_str.c_str()) != 0) {
            perror("chdir");
            _exit(126);
        }
        if (!env_overrides.empty()) {
            execve(resolved_exec.c_str(), argv.data(), envp.data());
        } else {
            execvp(argv[0], argv.data());
        }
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
        for (const auto& ext : split(pathext.empty() ? ".EXE;.COM;.CMD;.BAT" : pathext, ';')) {
            const auto lower = detail::to_lower_copy(ext);
            if (lower == ".exe" || lower == ".com" || lower == ".cmd" || lower == ".bat") {
                win_exts.push_back(lower);
            }
        }
        if (win_exts.empty()) win_exts = {".exe", ".com", ".cmd", ".bat"};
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
            return (ec ? candidate : abs).lexically_normal();
        }
    }
    return {};
}

std::string find_compiler_launcher() {
    for (const auto* name : {"ccache", "sccache"}) {
        const auto found = find_program(name);
        if (!found.empty()) {
            return found.lexically_normal().generic_string();
        }
    }
    return {};
}
} // namespace cmint
