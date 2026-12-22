#pragma once

#include "cmint/scaffold.hpp"

#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace cmint::terminal {
inline constexpr auto heading = "\033[1;36m";
inline constexpr auto accent = "\033[36m";
inline constexpr auto success = "\033[1;32m";
inline constexpr auto info = "\033[1;34m";
inline constexpr auto warning = "\033[1;33m";
inline constexpr auto error = "\033[1;31m";
inline constexpr auto hint = "\033[35m";
inline constexpr auto muted = "\033[90m";
inline constexpr auto bold = "\033[1m";
inline constexpr auto reset = "\033[0m";

inline bool enable_vt_mode(bool stderr_stream) {
#ifdef _WIN32
    const auto handle = GetStdHandle(stderr_stream ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    return GetConsoleMode(handle, &mode) &&
           ((mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) ||
            SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING));
#else
    (void)stderr_stream;
    return true;
#endif
}

inline bool supports_color(bool stderr_stream = false) {
    if (!environment("NO_COLOR").empty() || environment("TERM") == "dumb") return false;
#ifdef _WIN32
    return enable_vt_mode(stderr_stream);
#else
    return isatty(stderr_stream ? STDERR_FILENO : STDOUT_FILENO) != 0;
#endif
}

inline bool is_tty() {
#ifdef _WIN32
    DWORD in_mode = 0, out_mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &in_mode) &&
           GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &out_mode);
#else
    return isatty(STDIN_FILENO) != 0 && isatty(STDOUT_FILENO) != 0;
#endif
}

inline bool supports_unicode() {
    if (environment("TERM") == "dumb" || environment("CMINT_ASCII") == "1") return false;
#ifdef _WIN32
    return GetConsoleOutputCP() == CP_UTF8 || !environment("WT_SESSION").empty();
#else
    const auto has_utf8 = [](const std::string& val) {
        for (const auto* pat : {"UTF-8", "utf-8", "UTF8", "utf8"}) {
            if (val.find(pat) != std::string::npos) return true;
        }
        return false;
    };
    const auto lc_all = environment("LC_ALL");
    const auto lc_ctype = environment("LC_CTYPE");
    const auto lang = environment("LANG");
    if (!lc_all.empty()) return has_utf8(lc_all);
    if (!lc_ctype.empty()) return has_utf8(lc_ctype);
    if (!lang.empty()) return has_utf8(lang);
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
#endif
}

inline bool use_tui() {
    return is_tty() && !is_json_mode() &&
           environment("CMINT_PLAIN_UI").empty() &&
           environment("TERM") != "dumb";
}

inline const char* color(const char* style, bool stderr_stream = false) {
    if (stderr_stream) {
        static const bool stderr_color = supports_color(true);
        return stderr_color ? style : "";
    }
    static const bool stdout_color = supports_color(false);
    return stdout_color ? style : "";
}

inline const char* icon_ok() { return supports_unicode() ? "✔" : "[OK]"; }
inline const char* icon_err() { return supports_unicode() ? "✖" : "[ERR]"; }
inline const char* icon_warn() { return supports_unicode() ? "⚠" : "[WARN]"; }
inline const char* icon_info() { return supports_unicode() ? "ℹ" : "[i]"; }
inline const char* icon_hint() { return supports_unicode() ? "→" : "->"; }
inline const char* icon_collapsed() { return supports_unicode() ? "▸" : ">"; }
inline const char* icon_expanded() { return supports_unicode() ? "▾" : "v"; }

} // namespace cmint::terminal
