#pragma once

#include "cmint/scaffold.hpp"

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
inline constexpr auto warning = "\033[1;33m";
inline constexpr auto error = "\033[1;31m";
inline constexpr auto reset = "\033[0m";

inline bool supports_color(bool stderr_stream) {
    if (!environment("NO_COLOR").empty() || environment("TERM") == "dumb") return false;
#ifdef _WIN32
    const auto handle = GetStdHandle(stderr_stream ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    return GetConsoleMode(handle, &mode) &&
        ((mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) ||
         SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING));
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

inline const char* color(const char* style, bool stderr_stream = false) {
    if (stderr_stream) {
        static const bool stderr_color = supports_color(true);
        return stderr_color ? style : "";
    }
    static const bool stdout_color = supports_color(false);
    return stdout_color ? style : "";
}
}
