#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <regex>
#include <sstream>
#include <thread>

namespace cmint::tui {
namespace {

std::string format_elapsed(std::chrono::steady_clock::duration d) {
    const double secs = std::chrono::duration<double>(d).count();
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << secs << "s";
    return out.str();
}

const char* spinner_frame(std::size_t idx) {
    if (terminal::supports_unicode()) {
        static constexpr const char* frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        return frames[idx % 10];
    }
    static constexpr const char* ascii_frames[] = {"|", "/", "-", "\\"};
    return ascii_frames[idx % 4];
}

std::string render_bar(int current, int total, int width = 20) {
    if (total <= 0) return "";
    const double ratio = std::clamp(static_cast<double>(current) / static_cast<double>(total), 0.0, 1.0);
    const int filled = static_cast<int>(std::round(ratio * width));
    std::string bar;
    for (int i = 0; i < width; ++i) {
        if (terminal::supports_unicode()) {
            bar += (i < filled) ? "█" : "░";
        } else {
            bar += (i < filled) ? "#" : "-";
        }
    }
    return bar;
}

void clear_current_line() {
    std::cout << "\r\033[K" << std::flush;
}

} // namespace

std::optional<BuildProgress> parse_build_progress_line(std::string_view line) {
    // Strip trailing CR/whitespace.
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    // Ninja progress: [12/31] Building CXX object ...
    if (line.size() >= 5 && line.front() == '[') {
        const auto slash = line.find('/');
        const auto close = line.find(']');
        if (slash != std::string_view::npos && close != std::string_view::npos &&
            slash > 1 && close > slash + 1) {
            int cur = 0, total = 0;
            const auto r1 = std::from_chars(line.data() + 1, line.data() + slash, cur);
            const auto r2 = std::from_chars(line.data() + slash + 1, line.data() + close, total);
            if (r1.ec == std::errc{} && r1.ptr == line.data() + slash &&
                r2.ec == std::errc{} && r2.ptr == line.data() + close &&
                cur >= 0 && total > 0 && cur <= total) {
                std::string desc = trim(std::string(line.substr(close + 1)));
                return BuildProgress{cur, total, std::move(desc)};
            }
        }
    }
    // CTest progress: "  1/3 Test #1: cmint_tests ... Passed"
    static const std::regex ctest_re(R"(^\s*(\d+)\s*/\s*(\d+)\s+Test\s+#\d+:\s+(.+)$)");
    std::cmatch m;
    if (std::regex_match(line.data(), line.data() + line.size(), m, ctest_re)) {
        int cur = 0, total = 0;
        const std::string s1 = m[1].str();
        const std::string s2 = m[2].str();
        const auto r1 = std::from_chars(s1.data(), s1.data() + s1.size(), cur);
        const auto r2 = std::from_chars(s2.data(), s2.data() + s2.size(), total);
        if (r1.ec == std::errc{} && r2.ec == std::errc{} && total > 0 && cur <= total) {
            return BuildProgress{cur, total, trim(m[3].str())};
        }
    }
    return std::nullopt;
}

struct ScopedSpinner::Impl {
    std::mutex mu;
    std::string message;
    std::atomic<bool> active{true};
    std::atomic<bool> finalized{false};
    bool enabled{false};
    std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
    std::thread worker;

    explicit Impl(std::string msg) : message(std::move(msg)), enabled(terminal::use_tui()) {
        if (!enabled) return;
        worker = std::thread([this] {
            std::size_t frame = 0;
            while (active.load()) {
                std::string snapshot;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    snapshot = message;
                }
                std::cout << "\r\033[K"
                          << terminal::color(terminal::accent) << spinner_frame(frame++)
                          << terminal::color(terminal::reset) << ' ' << snapshot
                          << terminal::color(terminal::muted) << " ("
                          << format_elapsed(std::chrono::steady_clock::now() - start) << ')'
                          << terminal::color(terminal::reset) << std::flush;
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
            }
        });
    }

    void stop_thread() {
        active.store(false);
        if (worker.joinable()) worker.join();
    }

    void finish(const char* color_code, const char* icon, const std::string& final_msg) {
        if (finalized.exchange(true)) return;
        stop_thread();
        std::string msg;
        {
            std::lock_guard<std::mutex> lock(mu);
            msg = final_msg.empty() ? message : final_msg;
        }
        if (enabled) {
            std::cout << "\r\033[K"
                      << terminal::color(color_code) << icon << terminal::color(terminal::reset)
                      << ' ' << msg
                      << terminal::color(terminal::muted) << " ("
                      << format_elapsed(std::chrono::steady_clock::now() - start) << ')'
                      << terminal::color(terminal::reset) << '\n' << std::flush;
        }
    }
};

ScopedSpinner::ScopedSpinner(std::string message) : impl_(new Impl(std::move(message))) {}

ScopedSpinner::~ScopedSpinner() {
    if (impl_) {
        if (!impl_->finalized.load()) {
            impl_->stop_thread();
            if (impl_->enabled) clear_current_line();
        }
        delete impl_;
        impl_ = nullptr;
    }
}

void ScopedSpinner::update(std::string message) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->message = std::move(message);
}

void ScopedSpinner::succeed(const std::string& message) {
    if (impl_) impl_->finish(terminal::success, terminal::icon_ok(), message);
}

void ScopedSpinner::warn(const std::string& message) {
    if (impl_) impl_->finish(terminal::warning, terminal::icon_warn(), message);
}

void ScopedSpinner::fail(const std::string& message) {
    if (impl_) impl_->finish(terminal::error, terminal::icon_err(), message);
}

int run_build_with_progress(const std::string& label,
                            const std::vector<std::string>& arguments,
                            const fs::path& cwd,
                            const std::map<std::string, std::string>& env_overrides) {
    if (!terminal::use_tui()) {
        return run_passthrough(arguments, cwd, env_overrides);
    }
    const auto start = std::chrono::steady_clock::now();
    std::mutex mu;
    bool has_progress = false;
    BuildProgress latest{};
    std::string last_status = label + "...";
    std::atomic<bool> running{true};

    std::thread ticker([&] {
        std::size_t frame = 0;
        while (running.load()) {
            bool prog_flag = false;
            BuildProgress prog{};
            std::string status_copy;
            {
                std::lock_guard<std::mutex> lock(mu);
                prog_flag = has_progress;
                prog = latest;
                status_copy = last_status;
            }
            const auto elapsed = format_elapsed(std::chrono::steady_clock::now() - start);
            if (prog_flag && prog.total > 0) {
                std::string desc = prog.label;
                if (desc.size() > 48) desc = desc.substr(0, 45) + "...";
                std::cout << "\r\033[K"
                          << terminal::color(terminal::accent) << spinner_frame(frame++) << ' '
                          << '[' << render_bar(prog.current, prog.total) << "] "
                          << prog.current << '/' << prog.total
                          << terminal::color(terminal::reset) << "  " << desc
                          << terminal::color(terminal::muted) << " (" << elapsed << ')'
                          << terminal::color(terminal::reset) << std::flush;
            } else {
                std::string desc = status_copy;
                if (desc.size() > 64) desc = desc.substr(0, 61) + "...";
                std::cout << "\r\033[K"
                          << terminal::color(terminal::accent) << spinner_frame(frame++)
                          << terminal::color(terminal::reset) << ' ' << desc
                          << terminal::color(terminal::muted) << " (" << elapsed << ')'
                          << terminal::color(terminal::reset) << std::flush;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
        }
    });

    ProcessResult res{};
    try {
        res = run_streaming(arguments, cwd, env_overrides, [&](std::string_view line) {
            const auto parsed = parse_build_progress_line(line);
            std::lock_guard<std::mutex> lock(mu);
            if (parsed) {
                has_progress = true;
                latest = *parsed;
            } else {
                const auto trimmed = trim(std::string(line));
                if (!trimmed.empty() && !trimmed.starts_with("-- ")) {
                    last_status = label + ": " + trimmed;
                } else if (trimmed.starts_with("-- ")) {
                    last_status = label + ": " + trim(trimmed.substr(3));
                }
            }
        });
    } catch (...) {
        running.store(false);
        if (ticker.joinable()) ticker.join();
        clear_current_line();
        throw;
    }

    running.store(false);
    if (ticker.joinable()) ticker.join();

    const auto elapsed = format_elapsed(std::chrono::steady_clock::now() - start);
    if (res.code == 0) {
        std::cout << "\r\033[K"
                  << terminal::color(terminal::success) << terminal::icon_ok()
                  << terminal::color(terminal::reset) << ' ' << label
                  << terminal::color(terminal::muted) << " (" << elapsed << ')'
                  << terminal::color(terminal::reset) << '\n' << std::flush;
    } else {
        std::cout << "\r\033[K"
                  << terminal::color(terminal::error) << terminal::icon_err()
                  << terminal::color(terminal::reset) << ' ' << label << " failed"
                  << terminal::color(terminal::muted) << " (exit " << res.code << ", " << elapsed << ')'
                  << terminal::color(terminal::reset) << '\n' << std::flush;
        if (!res.output.empty()) {
            std::cerr << res.output;
            if (res.output.back() != '\n') std::cerr << '\n';
            std::cerr << std::flush;
        }
    }
    return res.code;
}

} // namespace cmint::tui
