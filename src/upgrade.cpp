#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <array>
#include <charconv>
#include <iostream>
#include <optional>
#include <regex>
#include <string>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace cmint {
namespace {
const std::regex& strict_semver_regex() {
    static const std::regex re("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$");
    return re;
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

fs::path resolve_default_install_dir(const fs::path& running_exe) {
    if (!running_exe.empty()) {
        std::error_code ec;
        const auto canon = fs::weakly_canonical(running_exe, ec);
        const auto parent = (ec ? running_exe : canon).parent_path();
        if (!parent.empty()) return parent;
    }
#ifdef _WIN32
    const auto local_app_data = environment("LOCALAPPDATA");
    if (local_app_data.empty()) {
        throw CmintError(ErrorCode::ValidationError,
                         "LOCALAPPDATA is not set; pass --install-dir <path> explicitly.");
    }
    return fs::path(local_app_data) / "cmint" / "bin";
#else
    const auto home = environment("HOME");
    if (home.empty()) {
        throw CmintError(ErrorCode::ValidationError,
                         "HOME is not set; pass --install-dir <path> explicitly.");
    }
    return fs::path(home) / ".local" / "bin";
#endif
}

bool check_dir_writable(const fs::path& dir) {
    std::error_code ec;
    fs::path probe = dir;
    while (!probe.empty() && !fs::exists(probe, ec)) {
        const auto parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }
    if (probe.empty() || !fs::is_directory(probe, ec)) return false;
#ifdef _WIN32
    const auto probe_file = probe / (".cmint-write-test-" +
                                     std::to_string(GetCurrentProcessId()) + "-" +
                                     std::to_string(GetTickCount64()));
    HANDLE h = CreateFileW(probe_file.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_EXISTS;
    }
    CloseHandle(h);
    return true;
#else
    return ::access(probe.c_str(), W_OK | X_OK) == 0;
#endif
}
} // namespace

namespace detail {
bool is_strict_semver(const std::string& v) {
    return std::regex_match(v, strict_semver_regex());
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

std::optional<std::string> query_latest_cmint_version() {
    const std::string url = "https://github.com/jacshuo/cmint/releases/latest";
    const auto curl = find_program("curl");
    if (!curl.empty()) {
        try {
            const auto res = run({curl.string(), "-fsSIL",
                                  "--proto", "=https", "--proto-redir", "=https", "--tlsv1.2",
                                  "--connect-timeout", "10", "--max-time", "20", "-o",
#ifdef _WIN32
                                  "NUL",
#else
                                  "/dev/null",
#endif
                                  "-w", "%{url_effective}", url}, {}, {}, 25);
            if (res.code == 0) {
                const auto eff = trim(res.output);
                const std::string expected_prefix = "https://github.com/jacshuo/cmint/releases/tag/v";
                if (eff.starts_with(expected_prefix)) {
                    auto tag = eff.substr(expected_prefix.size());
                    const auto q = tag.find_first_of("?#/");
                    if (q != std::string::npos) tag.resize(q);
                    if (is_strict_semver(tag)) return tag;
                }
            }
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}
} // namespace detail

UpgradeResult upgrade_command(const std::string& requested_version, const std::string& install_dir,
                              bool check_only, bool yes, bool dry_run, bool force) {
    std::string target_version = requested_version;
    if (target_version.starts_with('v')) target_version.erase(0, 1);
    if (!target_version.empty() && !detail::is_strict_semver(target_version)) {
        throw CmintError(ErrorCode::ValidationError,
                         "Invalid version format (expected major.minor.patch): " + requested_version);
    }

    if (target_version.empty()) {
        const auto latest = detail::query_latest_cmint_version();
        if (!latest)
            throw CmintError(ErrorCode::ToolFailed,
                             "Could not query latest cmint release from GitHub. Pass --version <X.Y.Z> or check network.");
        target_version = *latest;
    }
    if (!detail::is_strict_semver(target_version)) {
        throw CmintError(ErrorCode::ToolFailed,
                         "Resolved release version is not a valid major.minor.patch tag: " + target_version);
    }

    const int cmp = detail::compare_semver(CMINT_VERSION, target_version);
    UpgradeResult summary{CMINT_VERSION, target_version, cmp < 0};
    std::cout << "Current version: " << CMINT_VERSION << "\nTarget version:  " << target_version << '\n';
    if (check_only) {
        if (cmp < 0) std::cout << "Status: update available (run 'cmint upgrade' to install)\n";
        else if (cmp == 0) std::cout << "Status: already on latest version\n";
        else std::cout << "Status: local build is newer than target release\n";
        return summary;
    }

    if (cmp == 0 && !force) {
        std::cout << "Already up to date (cmint v" << target_version << "). Pass --force to reinstall.\n";
        return summary;
    }

    const auto running_exe = detail::current_executable_path();
    std::string effective_dir = trim(install_dir);
    if (effective_dir.empty()) {
        const auto default_dir = resolve_default_install_dir(running_exe);
        if (!yes && !dry_run) {
            effective_dir = trim(prompt("Install directory", default_dir.string()));
        } else {
            effective_dir = default_dir.string();
        }
    }
    effective_dir = detail::expand_user_path(effective_dir);
    if (effective_dir.empty()) {
        throw CmintError(ErrorCode::ValidationError, "Install directory cannot be empty.");
    }
    const auto resolved_install_dir = detail::normalize_root_path(fs::path(effective_dir));
    effective_dir = resolved_install_dir.string();

    if (!running_exe.empty()) {
        std::error_code ec;
        const auto running_dir = detail::normalize_root_path(
            fs::weakly_canonical(running_exe, ec).parent_path());
        if (!running_dir.empty() && resolved_install_dir != running_dir) {
            const std::string msg = "Installing to '" + effective_dir +
                                    "' differs from current running binary directory '" + running_dir.string() + "'.";
            record_warning(msg);
            if (!is_json_mode()) (dry_run ? std::cout : std::cerr) << (dry_run ? "[dry-run] " : "") << "Warning: " << msg << '\n';
        }
    }
    const auto path_cmint = find_program("cmint");
    if (!path_cmint.empty()) {
        std::error_code ec;
        const auto target_bin = resolved_install_dir / (host_os() == "Windows" ? "cmint.exe" : "cmint");
        if (fs::weakly_canonical(path_cmint, ec) != fs::weakly_canonical(target_bin, ec) &&
            path_cmint.parent_path() != resolved_install_dir) {
            const std::string msg = "'cmint' on PATH currently resolves to " + path_cmint.string() +
                                    " rather than " + target_bin.string() + ".";
            record_warning(msg);
            if (!is_json_mode()) (dry_run ? std::cout : std::cerr) << (dry_run ? "[dry-run] " : "") << "Warning: " << msg << '\n';
        }
    }

    if (cmp > 0) {
        if (dry_run) {
            const std::string msg = "Target v" + target_version + " is older than current v" +
                                    std::string(CMINT_VERSION) + " (downgrade; requires --force in non-interactive mode).";
            record_warning(msg);
            if (!is_json_mode()) std::cout << "[dry-run] Warning: " << msg << '\n';
        } else if (yes && !force) {
            throw CmintError(ErrorCode::ValidationError,
                             "Refusing to downgrade cmint from v" + std::string(CMINT_VERSION) +
                             " to v" + target_version + " without --force.");
        } else if (!yes && !force) {
            if (!confirm("Downgrade cmint from v" + std::string(CMINT_VERSION) +
                         " to v" + target_version + "?", false,
                         "Replaces the installed cmint binary with an older release. Some newer project config fields or commands may not exist in that version.",
                         true)) {
                throw InputCancelled("Upgrade cancelled.");
            }
        }
    } else if (!dry_run && !yes) {
        if (!confirm("Download and install cmint v" + target_version + " into " + effective_dir +
                     " (archive SHA-256 verified)", true,
                     "Overwrites the existing cmint binary atomically after verifying the release checksum.")) {
            throw InputCancelled("Upgrade cancelled.");
        }
    }

    std::map<std::string, std::string> env_overrides{
        {"CMINT_VERSION", target_version},
        {"CMINT_INSTALL_DIR", effective_dir},
        {"CMINT_BASE_URL", ""},
        {"CMINT_REPO", ""}
    };

#ifdef _WIN32
    const std::string tag_url = "https://raw.githubusercontent.com/jacshuo/cmint/v" +
                                target_version + "/scripts/install.ps1";
    std::cout << "Installer URL: " << tag_url << '\n';
    if (dry_run) {
        std::cout << "[dry-run] " << (cmp > 0 ? "downgrade" : "upgrade") << " cmint to v" << target_version
                  << " in " << effective_dir << " via " << tag_url << '\n';
        return summary;
    }
    if (!check_dir_writable(resolved_install_dir)) {
        throw CmintError(ErrorCode::IoError,
                         "Install directory is not writable: " + effective_dir,
                         "Pass --install-dir <path> to specify a writable directory.");
    }
    const auto pwsh = find_program("pwsh");
    const auto shell = pwsh.empty() ? find_program("powershell") : pwsh;
    if (shell.empty()) throw CmintError(ErrorCode::ToolFailed, "PowerShell not found on PATH");
    // Constant script pinned strictly to the requested tag URL; parameters pass via env block.
    const std::string ps_cmd =
        "$ErrorActionPreference = 'Stop'; "
        "$ProgressPreference = 'SilentlyContinue'; "
        "[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12; "
        "$ver = $env:CMINT_VERSION; "
        "$tagUrl = \"https://raw.githubusercontent.com/jacshuo/cmint/v$ver/scripts/install.ps1\"; "
        "$script = [string](Invoke-RestMethod -TimeoutSec 60 -Uri $tagUrl -Headers @{ 'User-Agent' = 'cmint-upgrader' }); "
        "if ([string]::IsNullOrWhiteSpace($script)) { throw 'Empty installer script response' }; "
        "& ([scriptblock]::Create($script)); "
        "exit 0";
    if (!is_json_mode()) {
        const int code = run_passthrough({shell.string(), "-NoProfile", "-Command", ps_cmd}, {}, env_overrides);
        if (code != 0)
            throw CmintError(ErrorCode::ToolFailed, "Upgrade failed with exit code " + std::to_string(code));
    } else {
        const auto res = run({shell.string(), "-NoProfile", "-Command", ps_cmd}, {}, env_overrides, 180);
        if (res.code != 0) {
            throw CmintError(ErrorCode::ToolFailed,
                             "Upgrade failed with exit code " + std::to_string(res.code) +
                             (res.output.empty() ? "" : "\n" + res.output));
        }
    }
#else
    const std::string tag_url = "https://raw.githubusercontent.com/jacshuo/cmint/v" +
                                target_version + "/scripts/install.sh";
    std::cout << "Installer URL: " << tag_url << '\n';
    if (dry_run) {
        std::cout << "[dry-run] " << (cmp > 0 ? "downgrade" : "upgrade") << " cmint to v" << target_version
                  << " in " << effective_dir << " via " << tag_url << '\n';
        return summary;
    }
    if (!check_dir_writable(resolved_install_dir)) {
        throw CmintError(ErrorCode::IoError,
                         "Install directory is not writable: " + effective_dir,
                         "Pass --install-dir <path> to specify a writable directory.");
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

    const auto dl = run({curl.string(), "-fsSL",
                         "--proto", "=https", "--proto-redir", "=https", "--tlsv1.2",
                         "--connect-timeout", "10", "--max-time", "60",
                         "-o", script_file.string(), tag_url}, {}, {}, 75);
    std::error_code sz_ec;
    if (dl.code != 0 || fs::file_size(script_file, sz_ec) == 0 || sz_ec) {
        throw CmintError(ErrorCode::ToolFailed,
                         "Failed to download cmint installer script from " + tag_url +
                         (dl.output.empty() ? "" : ":\n" + dl.output));
    }
    if (!is_json_mode()) {
        const int code = run_passthrough({"/bin/sh", script_file.string()}, {}, env_overrides);
        if (code != 0)
            throw CmintError(ErrorCode::ToolFailed, "Upgrade failed with exit code " + std::to_string(code));
    } else {
        const auto res = run({"/bin/sh", script_file.string()}, {}, env_overrides, 180);
        if (res.code != 0) {
            throw CmintError(ErrorCode::ToolFailed,
                             "Upgrade failed with exit code " + std::to_string(res.code) +
                             (res.output.empty() ? "" : "\n" + res.output));
        }
    }
#endif
    return summary;
}
} // namespace cmint
