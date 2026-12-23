#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cctype>
#include <deque>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace cmint::tui {
namespace {

using namespace ftxui;

std::vector<std::string> split_lines_lf(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            if (pos < text.size()) {
                auto line = text.substr(pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                lines.push_back(std::move(line));
            }
            break;
        }
        auto line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        pos = nl + 1;
    }
    return lines;
}

bool looks_binary(const std::string& data) {
    const std::size_t probe = std::min<std::size_t>(data.size(), 4096);
    for (std::size_t i = 0; i < probe; ++i) {
        if (data[i] == '\0') return true;
    }
    return false;
}

std::string format_bytes(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + "B";
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(1);
    if (bytes < 1024ULL * 1024ULL) {
        out << (static_cast<double>(bytes) / 1024.0) << "KB";
    } else {
        out << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << "MB";
    }
    return out.str();
}

std::string compact_timestamp(const std::string& iso) {
    // Expects YYYY-MM-DDTHH:MM:SS...
    if (iso.size() >= 19 && iso[4] == '-' && iso[7] == '-' && iso[10] == 'T') {
        return iso.substr(5, 5) + " " + iso.substr(11, 8);
    }
    return iso;
}

std::string entry_search_haystack(const HistoryEntry& e) {
    std::string text = e.command + " " + e.summary + " " + e.id + " " + e.timestamp + " #" + std::to_string(e.seq);
    for (const auto& f : e.files) {
        text += ' ';
        text += f.path;
    }
    return search_key(text);
}

std::string join_stats(const HistoryEntry& e, int& added, int& modified, int& removed) {
    added = 0;
    modified = 0;
    removed = 0;
    for (const auto& f : e.files) {
        if (f.kind == "added") ++added;
        else if (f.kind == "removed") ++removed;
        else ++modified;
    }
    std::ostringstream out;
    if (added > 0) out << "+" << added;
    if (modified > 0) {
        if (!out.str().empty()) out << ' ';
        out << "~" << modified;
    }
    if (removed > 0) {
        if (!out.str().empty()) out << ' ';
        out << "-" << removed;
    }
    return out.str().empty() ? "0" : out.str();
}

} // namespace

std::vector<std::string> compute_compact_diff(const std::optional<std::string>& before_bytes,
                                              const std::optional<std::string>& after_bytes,
                                              std::size_t max_lines) {
    std::vector<std::string> out;
    const bool has_before = before_bytes.has_value();
    const bool has_after = after_bytes.has_value();
    if (!has_before && !has_after) return out;

    if ((has_before && looks_binary(*before_bytes)) || (has_after && looks_binary(*after_bytes))) {
        const std::uint64_t bsz = has_before ? before_bytes->size() : 0;
        const std::uint64_t asz = has_after ? after_bytes->size() : 0;
        out.push_back("  [binary file: " + format_bytes(bsz) + " -> " + format_bytes(asz) + "]");
        return out;
    }

    const auto a = has_before ? split_lines_lf(*before_bytes) : std::vector<std::string>{};
    const auto b = has_after ? split_lines_lf(*after_bytes) : std::vector<std::string>{};

    if (!has_before) {
        for (const auto& line : b) {
            if (out.size() >= max_lines) {
                out.push_back("  ... (" + std::to_string(b.size() - max_lines) + " more line(s))");
                break;
            }
            out.push_back("+ " + line);
        }
        return out;
    }
    if (!has_after) {
        for (const auto& line : a) {
            if (out.size() >= max_lines) {
                out.push_back("  ... (" + std::to_string(a.size() - max_lines) + " more line(s))");
                break;
            }
            out.push_back("- " + line);
        }
        return out;
    }

    // Trim common prefix and suffix for a crisp, fast diff preview.
    std::size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) ++prefix;
    std::size_t suffix = 0;
    while (suffix < (a.size() - prefix) && suffix < (b.size() - prefix) &&
           a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }

    const std::size_t ctx = 2;
    const std::size_t ctx_start = prefix > ctx ? prefix - ctx : 0;
    auto push_line = [&](const std::string& line) {
        if (out.size() < max_lines) {
            out.push_back(line);
            return true;
        }
        return false;
    };

    if (ctx_start > 0) push_line("  ... (" + std::to_string(ctx_start) + " unchanged line(s))");
    for (std::size_t i = ctx_start; i < prefix; ++i) {
        if (!push_line("  " + a[i])) break;
    }

    const std::size_t a_mid_end = a.size() - suffix;
    const std::size_t b_mid_end = b.size() - suffix;
    bool truncated = false;
    for (std::size_t i = prefix; i < a_mid_end; ++i) {
        if (!push_line("- " + a[i])) {
            truncated = true;
            break;
        }
    }
    if (!truncated) {
        for (std::size_t i = prefix; i < b_mid_end; ++i) {
            if (!push_line("+ " + b[i])) {
                truncated = true;
                break;
            }
        }
    }
    if (!truncated) {
        const std::size_t ctx_end = std::min(suffix, ctx);
        for (std::size_t i = 0; i < ctx_end; ++i) {
            if (!push_line("  " + a[a_mid_end + i])) {
                truncated = true;
                break;
            }
        }
        if (!truncated && suffix > ctx_end) {
            push_line("  ... (" + std::to_string(suffix - ctx_end) + " unchanged line(s))");
        }
    }
    if (truncated) {
        out.push_back("  ... (diff truncated)");
    }
    return out;
}

void run_interactive_history(const fs::path& root) {
    auto screen = ScreenInteractive::FullscreenAlternateScreen();
    const BorderStyle bstyle = terminal::supports_unicode() ? ROUNDED : LIGHT;

    HistoryTimeline tl = load_history_timeline(root, true);
    std::string filter_text;
    bool search_focused = false;
    bool show_managed = false;
    int selected_row = 0;
    int selected_file_idx = 0;
    int inspector_scroll = 0;
    std::string status_toast;
    bool toast_is_error = false;

    struct TimelineRow {
        bool is_head{false};
        std::size_t entry_index{0};
    };
    std::vector<TimelineRow> rows;

    struct RowBox {
        int row_index{};
        Box box;
    };
    std::deque<RowBox> rendered_rows;
    Box inspector_pane_box;

    auto rebuild_rows = [&](bool focus_next_undo = false) {
        rows.clear();
        const auto key = search_key(filter_text);
        bool head_added = false;
        int default_sel = 0;

        for (std::size_t rev = tl.entries.size(); rev-- > 0;) {
            if (key.empty() && !head_added && rev + 1 == tl.cursor) {
                rows.push_back({true, 0});
                head_added = true;
            }
            if (!key.empty() && entry_search_haystack(tl.entries[rev]).find(key) == std::string::npos) {
                continue;
            }
            if (tl.cursor > 0 && rev == tl.cursor - 1) {
                default_sel = static_cast<int>(rows.size());
            }
            rows.push_back({false, rev});
        }
        if (key.empty() && !head_added) {
            rows.push_back({true, 0});
        }

        if (focus_next_undo) {
            selected_row = default_sel;
        }
        if (rows.empty()) {
            selected_row = 0;
        } else {
            selected_row = std::clamp(selected_row, 0, static_cast<int>(rows.size()) - 1);
        }
        selected_file_idx = 0;
        inspector_scroll = 0;
    };

    auto reload_timeline = [&](bool focus_next_undo = false) {
        tl = load_history_timeline(root, true);
        rebuild_rows(focus_next_undo);
    };

    rebuild_rows(true);

    auto run_action = [&](bool is_undo, bool force) {
        try {
            // Capture stdout so interactive screen doesn't get corrupted.
            std::ostringstream sink;
            std::streambuf* old_buf = std::cout.rdbuf(sink.rdbuf());
            std::streambuf* old_err = std::cerr.rdbuf(sink.rdbuf());
            try {
                if (is_undo) {
                    undo_command(root, false, force, true, false, false, 1);
                } else {
                    redo_command(root, false, force, true, false, false, 1);
                }
            } catch (...) {
                std::cout.rdbuf(old_buf);
                std::cerr.rdbuf(old_err);
                throw;
            }
            std::cout.rdbuf(old_buf);
            std::cerr.rdbuf(old_err);
            std::string msg = trim(sink.str());
            const auto last_nl = msg.rfind('\n');
            if (last_nl != std::string::npos) msg = trim(msg.substr(last_nl + 1));
            status_toast = std::string(terminal::icon_ok()) + " " + msg;
            toast_is_error = false;
            reload_timeline(true);
        } catch (const std::exception& err) {
            status_toast = std::string(terminal::icon_err()) + " " + err.what();
            toast_is_error = true;
            reload_timeline(false);
        }
    };

    InputOption input_opt;
    input_opt.placeholder = "Filter by command, file, timestamp, #seq...  (press / to focus)";
    input_opt.on_change = [&] { rebuild_rows(false); };
    auto search_input = Input(&filter_text, input_opt);

    auto visible_files_for = [&](const HistoryEntry& e) {
        std::vector<const HistoryFileRecord*> list;
        for (const auto& f : e.files) {
            if (!show_managed && f.path.starts_with(".cmint/")) continue;
            list.push_back(&f);
        }
        if (list.empty() && !e.files.empty()) {
            for (const auto& f : e.files) list.push_back(&f);
        }
        return list;
    };

    auto render_timeline_pane = [&] {
        rendered_rows.clear();
        if (tl.entries.empty()) {
            return vbox({
                filler(),
                text("No recorded operations yet.") | center | color(Color::GrayLight),
                text("Run add/edit/remove/set/deps/vendor/format/ci init to record history.") | center | color(Color::GrayDark),
                filler(),
            }) | flex;
        }
        if (rows.empty()) {
            return text("No matching operations.") | color(Color::GrayDark) | flex;
        }

        const int view_h = std::max(6, screen.dimy() - 9);
        int start = 0;
        if (selected_row >= view_h / 2) start = selected_row - view_h / 2;
        if (start + view_h > static_cast<int>(rows.size())) {
            start = std::max(0, static_cast<int>(rows.size()) - view_h);
        }
        const int end = std::min(static_cast<int>(rows.size()), start + view_h);

        Elements lines;
        for (int i = start; i < end; ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            const bool is_sel = (i == selected_row);
            Element elem;
            if (row.is_head) {
                const std::string glyph = terminal::supports_unicode() ? "◆ " : "* ";
                elem = hbox({
                    text(glyph + "HEAD · Current Workspace ") | bold | color(Color::CyanLight),
                    separator() | color(Color::Cyan),
                });
                if (is_sel) elem = elem | bgcolor(Color::RGB(24, 52, 68));
            } else {
                const auto& e = tl.entries[row.entry_index];
                const bool applied = row.entry_index < tl.cursor;
                const bool next_undo = tl.cursor > 0 && row.entry_index == tl.cursor - 1;
                const bool next_redo = tl.cursor < tl.entries.size() && row.entry_index == tl.cursor;
                bool any_dirty = false;
                for (const auto& f : e.files) {
                    if (f.dirty) any_dirty = true;
                }
                int a = 0, m = 0, r = 0;
                const auto stats = join_stats(e, a, m, r);
                const std::string glyph = applied
                    ? (terminal::supports_unicode() ? "● " : "* ")
                    : (terminal::supports_unicode() ? "○ " : "o ");
                Color glyph_color = next_undo ? Color::GreenLight
                                  : next_redo ? Color::Yellow
                                  : applied   ? Color::Green
                                              : Color::GrayDark;
                std::string badge = next_undo ? "[NEXT UNDO]"
                                  : next_redo ? "[NEXT REDO]"
                                  : applied   ? "[APPLIED]"
                                              : "[UNDONE]";
                Color badge_col = next_undo ? Color::CyanLight
                                : next_redo ? Color::YellowLight
                                : applied   ? Color::Green
                                            : Color::GrayDark;

                Elements row_parts;
                row_parts.push_back(text(is_sel ? (terminal::supports_unicode() ? "❯ " : "> ") : "  ") |
                                    bold | color(Color::CyanLight));
                row_parts.push_back(text(glyph) | color(glyph_color));
                row_parts.push_back(text("#" + std::to_string(e.seq) + " ") |
                                    color(applied ? Color::White : Color::GrayDark) | bold);
                row_parts.push_back(text(e.command + " ") |
                                    color(applied ? Color::White : Color::GrayLight) |
                                    (is_sel ? bold : nothing));
                row_parts.push_back(text(badge + " ") | color(badge_col) | bold);
                if (any_dirty) {
                    row_parts.push_back(text("[DIRTY] ") | color(Color::RedLight) | bold);
                }
                row_parts.push_back(filler());
                row_parts.push_back(text(stats + " ") | color(Color::Cyan));
                row_parts.push_back(text(compact_timestamp(e.timestamp)) | color(Color::GrayDark));
                elem = hbox(std::move(row_parts));
                if (is_sel) elem = elem | bgcolor(Color::RGB(32, 48, 72));
            }
            RowBox rb{i, Box{}};
            rendered_rows.push_back(rb);
            lines.push_back(elem | reflect(rendered_rows.back().box));
        }
        return vbox(std::move(lines)) | flex;
    };

    auto render_inspector_pane = [&] {
        if (tl.entries.empty() || rows.empty()) {
            return text("No operation selected.") | color(Color::GrayDark) | flex;
        }
        const auto& row = rows[static_cast<std::size_t>(selected_row)];
        if (row.is_head) {
            return vbox({
                text("HEAD · Current Workspace") | bold | color(Color::CyanLight),
                separator(),
                text("Undo available: " + std::to_string(tl.cursor) + " step(s)") | color(Color::GreenLight),
                text("Redo available: " + std::to_string(tl.entries.size() - tl.cursor) + " step(s)") | color(Color::YellowLight),
                separatorEmpty(),
                text("Shortcuts inside this view:") | bold | color(Color::White),
                text("  u / U   Undo latest operation (safe / --force)") | color(Color::GrayLight),
                text("  r / R   Redo undone operation (safe / --force)") | color(Color::GrayLight),
                text("  Tab     Cycle diff preview file") | color(Color::GrayLight),
                text("  m       Toggle .cmint/ managed files") | color(Color::GrayLight),
            }) | flex | reflect(inspector_pane_box);
        }

        const auto& e = tl.entries[row.entry_index];
        const bool applied = row.entry_index < tl.cursor;
        const bool next_undo = tl.cursor > 0 && row.entry_index == tl.cursor - 1;
        const bool next_redo = tl.cursor < tl.entries.size() && row.entry_index == tl.cursor;
        int added = 0, modified = 0, removed = 0;
        const auto stats = join_stats(e, added, modified, removed);

        int dirty_count = 0;
        for (const auto& f : e.files) {
            if (f.dirty) ++dirty_count;
        }

        Elements lines;
        std::string status_label = next_undo ? "NEXT UNDO"
                                 : next_redo ? "NEXT REDO"
                                 : applied   ? "APPLIED"
                                             : "UNDONE";
        Color status_col = next_undo ? Color::CyanLight
                         : next_redo ? Color::YellowLight
                         : applied   ? Color::Green
                                     : Color::GrayDark;
        lines.push_back(hbox({
            text("#" + std::to_string(e.seq) + " " + e.command) | bold | color(Color::White),
            text("  [" + status_label + "]") | bold | color(status_col),
        }));
        lines.push_back(separator());
        lines.push_back(hbox({text("Command: ") | color(Color::GrayLight) | dim,
                              paragraph(e.summary) | color(Color::CyanLight)}));
        lines.push_back(hbox({text("Time:    ") | color(Color::GrayLight) | dim,
                              text(e.timestamp) | color(Color::White)}));
        lines.push_back(hbox({text("ID:      ") | color(Color::GrayLight) | dim,
                              text(e.id) | color(Color::GrayLight)}));
        lines.push_back(hbox({text("Changes: ") | color(Color::GrayLight) | dim,
                              text("+" + std::to_string(added) + " ") | color(Color::GreenLight),
                              text("~" + std::to_string(modified) + " ") | color(Color::YellowLight),
                              text("-" + std::to_string(removed) + "  (" + stats + ")") | color(Color::RedLight)}));

        if (dirty_count > 0) {
            lines.push_back(separatorEmpty());
            const std::string action_hint = next_undo ? "press U to force undo" : "press R to force redo";
            lines.push_back(text(std::string(terminal::icon_warn()) + " " + std::to_string(dirty_count) +
                                 " file(s) modified locally — " + action_hint) |
                            bold | color(Color::RedLight));
        }

        if (!e.skipped_external.empty()) {
            lines.push_back(text(std::string(terminal::icon_info()) + " " +
                                 std::to_string(e.skipped_external.size()) +
                                 " large external file(s) exceeded snapshot cap") |
                            color(Color::Yellow));
        }

        const auto vis_files = visible_files_for(e);
        int hidden_managed = static_cast<int>(e.files.size()) - static_cast<int>(vis_files.size());
        selected_file_idx = vis_files.empty() ? 0
            : std::clamp(selected_file_idx, 0, static_cast<int>(vis_files.size()) - 1);

        lines.push_back(separatorEmpty());
        std::string files_header = "Touched Files (" + std::to_string(vis_files.size()) + ")";
        if (hidden_managed > 0 && !show_managed) {
            files_header += "  [+" + std::to_string(hidden_managed) + " .cmint/ hidden, press m]";
        }
        lines.push_back(text(files_header) | bold | color(Color::Cyan));

        for (std::size_t i = 0; i < vis_files.size(); ++i) {
            const auto& f = *vis_files[i];
            const bool active_file = (static_cast<int>(i) == selected_file_idx);
            const char sym = f.kind == "added" ? '+' : (f.kind == "removed" ? '-' : '~');
            Color sym_col = f.kind == "added" ? Color::GreenLight
                          : f.kind == "removed" ? Color::RedLight
                                                : Color::YellowLight;
            std::string size_str;
            if (f.kind == "added") size_str = format_bytes(f.after_size);
            else if (f.kind == "removed") size_str = format_bytes(f.before_size);
            else size_str = format_bytes(f.before_size) + " -> " + format_bytes(f.after_size);
            auto frow = hbox({
                text(active_file ? (terminal::supports_unicode() ? " ❯ " : " > ") : "   ") | color(Color::CyanLight),
                text(std::string(1, sym) + " ") | bold | color(sym_col),
                text(f.path) | color(active_file ? Color::White : Color::GrayLight) | (active_file ? bold : nothing),
                text("  (" + size_str + ")") | color(Color::GrayDark),
                f.dirty ? text(" [DIRTY]") | bold | color(Color::RedLight) : text(""),
            });
            if (active_file) frow = frow | bgcolor(Color::RGB(28, 38, 56));
            lines.push_back(std::move(frow));
        }

        if (!vis_files.empty()) {
            const auto& f = *vis_files[static_cast<std::size_t>(selected_file_idx)];
            lines.push_back(separatorEmpty());
            lines.push_back(text("Diff Preview: " + f.path) | bold | color(Color::GreenLight));
            const auto before_blob = f.before_exists ? detail::read_history_blob(root, e.id, f.before_blob) : std::nullopt;
            const auto after_blob = f.after_exists ? detail::read_history_blob(root, e.id, f.after_blob) : std::nullopt;
            const auto diff_lines = compute_compact_diff(before_blob, after_blob, 48);
            if (diff_lines.empty()) {
                lines.push_back(text("  (no diff content)") | color(Color::GrayDark));
            } else {
                for (const auto& dl : diff_lines) {
                    Color c = Color::GrayLight;
                    if (dl.starts_with("+ ")) c = Color::GreenLight;
                    else if (dl.starts_with("- ")) c = Color::RedLight;
                    else if (dl.starts_with("  ...")) c = Color::GrayDark;
                    lines.push_back(text(dl) | color(c));
                }
            }
        }

        const int view_h = std::max(6, screen.dimy() - 9);
        inspector_scroll = std::clamp(inspector_scroll, 0, std::max(0, static_cast<int>(lines.size()) - view_h));
        if (inspector_scroll > 0 && inspector_scroll < static_cast<int>(lines.size())) {
            lines.erase(lines.begin(), lines.begin() + inspector_scroll);
        }
        return vbox(std::move(lines)) | flex | reflect(inspector_pane_box);
    };

    auto container = Container::Vertical({search_input});
    auto renderer = Renderer(container, [&] {
        Elements header_items;
        header_items.push_back(text(" cmint history ") | bold | bgcolor(Color::Cyan) | color(Color::Black));
        header_items.push_back(text("  " + tl.project_name) | bold | color(Color::White));
        header_items.push_back(text("  [" + std::to_string(tl.entries.size()) + "/" +
                                    std::to_string(tl.max_entries) + " slots]") | color(Color::GrayLight));
        header_items.push_back(text("  Undo: " + std::to_string(tl.cursor)) | bold | color(Color::GreenLight));
        header_items.push_back(text(" | Redo: " + std::to_string(tl.entries.size() - tl.cursor)) |
                               bold | color(Color::YellowLight));
        header_items.push_back(filler());
        if (!status_toast.empty()) {
            header_items.push_back(text(status_toast + " ") | bold |
                                   color(toast_is_error ? Color::RedLight : Color::GreenLight));
        }

        auto search_bar = hbox({
            text(" / ") | color(search_focused ? Color::Cyan : Color::GrayDark),
            search_input->Render() | flex,
            !filter_text.empty()
                ? text(" (" + std::to_string(rows.size()) + " rows) ") | color(Color::Yellow)
                : text(""),
        }) | borderStyled(bstyle, search_focused ? Color::Cyan : Color::GrayDark);

        auto left_window = window(text(" Operation Timeline (max 10) ") | bold | color(Color::CyanLight),
                                  render_timeline_pane()) |
                           size(WIDTH, EQUAL, std::max(40, screen.dimx() * 46 / 100)) | flex;
        auto right_window = window(text(" Audit Inspector & Diff ") | bold | color(Color::GreenLight),
                                   render_inspector_pane()) | flex;

        auto footer = text(" ↑↓/j/k navigate · u/U undo(force) · r/R redo(force) · Tab diff file · m .cmint/ · / filter · q quit ") |
                      color(Color::GrayLight) | bgcolor(Color::RGB(24, 30, 42));

        return vbox({
            hbox(std::move(header_items)),
            search_bar,
            hbox({std::move(left_window), std::move(right_window)}) | flex,
            std::move(footer),
        });
    });

    auto root_comp = CatchEvent(renderer, [&](Event event) {
        if (event == Event::CtrlC) {
            screen.Exit();
            return true;
        }
        if (event.is_mouse()) {
            const auto& m = event.mouse();
            if (m.button == Mouse::WheelUp) {
                if (inspector_pane_box.Contain(m.x, m.y)) {
                    inspector_scroll = std::max(0, inspector_scroll - 2);
                } else if (!rows.empty()) {
                    selected_row = std::max(0, selected_row - 1);
                    selected_file_idx = 0;
                    inspector_scroll = 0;
                }
                return true;
            }
            if (m.button == Mouse::WheelDown) {
                if (inspector_pane_box.Contain(m.x, m.y)) {
                    inspector_scroll += 2;
                } else if (!rows.empty()) {
                    selected_row = std::min(static_cast<int>(rows.size()) - 1, selected_row + 1);
                    selected_file_idx = 0;
                    inspector_scroll = 0;
                }
                return true;
            }
            if (m.button == Mouse::Left && m.motion == Mouse::Pressed) {
                for (const auto& rb : rendered_rows) {
                    if (rb.box.Contain(m.x, m.y)) {
                        if (rb.row_index >= 0 && rb.row_index < static_cast<int>(rows.size())) {
                            search_focused = false;
                            selected_row = rb.row_index;
                            selected_file_idx = 0;
                            inspector_scroll = 0;
                        }
                        return true;
                    }
                }
            }
        }

        if (search_focused) {
            if (event == Event::Escape) {
                if (!filter_text.empty()) {
                    filter_text.clear();
                    rebuild_rows(false);
                }
                search_focused = false;
                return true;
            }
            if (event == Event::Return) {
                search_focused = false;
                return true;
            }
            return false;
        }

        if (event == Event::Character('q') || event == Event::Escape) {
            if (!filter_text.empty()) {
                filter_text.clear();
                rebuild_rows(false);
                return true;
            }
            screen.Exit();
            return true;
        }
        if (event == Event::Character('/')) {
            search_focused = true;
            search_input->TakeFocus();
            return true;
        }
        if (event == Event::ArrowUp || event == Event::Character('k')) {
            if (!rows.empty()) {
                selected_row = std::max(0, selected_row - 1);
                selected_file_idx = 0;
                inspector_scroll = 0;
            }
            return true;
        }
        if (event == Event::ArrowDown || event == Event::Character('j')) {
            if (!rows.empty()) {
                selected_row = std::min(static_cast<int>(rows.size()) - 1, selected_row + 1);
                selected_file_idx = 0;
                inspector_scroll = 0;
            }
            return true;
        }
        if (event == Event::Tab || event == Event::Character(']')) {
            if (!rows.empty() && !rows[static_cast<std::size_t>(selected_row)].is_head) {
                const auto& e = tl.entries[rows[static_cast<std::size_t>(selected_row)].entry_index];
                const auto vf = visible_files_for(e);
                if (!vf.empty()) {
                    selected_file_idx = (selected_file_idx + 1) % static_cast<int>(vf.size());
                    inspector_scroll = 0;
                }
            }
            return true;
        }
        if (event == Event::TabReverse || event == Event::Character('[')) {
            if (!rows.empty() && !rows[static_cast<std::size_t>(selected_row)].is_head) {
                const auto& e = tl.entries[rows[static_cast<std::size_t>(selected_row)].entry_index];
                const auto vf = visible_files_for(e);
                if (!vf.empty()) {
                    selected_file_idx = (selected_file_idx - 1 + static_cast<int>(vf.size())) %
                                        static_cast<int>(vf.size());
                    inspector_scroll = 0;
                }
            }
            return true;
        }
        if (event == Event::Character('m')) {
            show_managed = !show_managed;
            selected_file_idx = 0;
            inspector_scroll = 0;
            status_toast = show_managed ? "Showing .cmint/ managed files" : "Hiding .cmint/ managed files";
            toast_is_error = false;
            return true;
        }
        if (event == Event::Character('u')) {
            run_action(true, false);
            return true;
        }
        if (event == Event::Character('U')) {
            run_action(true, true);
            return true;
        }
        if (event == Event::Character('r')) {
            run_action(false, false);
            return true;
        }
        if (event == Event::Character('R')) {
            run_action(false, true);
            return true;
        }
        return true;
    });

    screen.Loop(root_comp);
}

} // namespace cmint::tui
