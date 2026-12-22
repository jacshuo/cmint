#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cctype>
#include <iostream>
#include <set>
#include <sstream>
#include <vector>

namespace cmint::tui {
namespace {

using namespace ftxui;

std::size_t levenshtein_distance(std::string_view a, std::string_view b) {
    const std::size_t m = a.size();
    const std::size_t n = b.size();
    if (m == 0) return n;
    if (n == 0) return m;
    std::vector<std::size_t> prev(n + 1), cur(n + 1);
    for (std::size_t j = 0; j <= n; ++j) prev[j] = j;
    for (std::size_t i = 1; i <= m; ++i) {
        cur[0] = i;
        for (std::size_t j = 1; j <= n; ++j) {
            const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[n];
}

Elements wrapped_paragraph(const std::string& text_value, Color fg, bool dim_text = false) {
    Elements lines;
    std::istringstream in(text_value);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Element el = paragraph(line) | color(fg);
        if (dim_text) el = el | dim;
        lines.push_back(std::move(el));
    }
    return lines;
}

void print_collapsed_answer(const std::string& label, const std::string& answer) {
    std::cout << terminal::color(terminal::success) << terminal::icon_ok() << ' '
              << terminal::color(terminal::reset) << terminal::color(terminal::bold) << label
              << terminal::color(terminal::reset) << ": "
              << terminal::color(terminal::accent) << answer
              << terminal::color(terminal::reset) << '\n' << std::flush;
}

std::string extract_error_hint(const std::runtime_error& err) {
    if (const auto* cm = dynamic_cast<const CmintError*>(&err)) {
        return cm->hint();
    }
    return {};
}

BorderStyle active_border_style() {
    return terminal::supports_unicode() ? ROUNDED : LIGHT;
}

} // namespace

std::optional<std::string> suggest_closest_match(const std::vector<std::string>& items,
                                                 const std::string& query) {
    if (items.empty() || query.empty()) return std::nullopt;
    const auto key = search_key(query);
    if (key.empty()) return std::nullopt;
    std::string best;
    std::size_t best_dist = std::string::npos;
    for (const auto& item : items) {
        const auto cand = search_key(item);
        const auto leaf = search_key(fs::path(item).filename().string());
        std::size_t d = levenshtein_distance(key, cand);
        if (!leaf.empty() && leaf != cand) {
            d = std::min(d, levenshtein_distance(key, leaf));
        }
        if (d < best_dist) {
            best_dist = d;
            best = item;
        }
    }
    const std::size_t threshold = std::max<std::size_t>(2, (key.size() + 1) / 3);
    if (best_dist > 0 && best_dist <= threshold) return best;
    return std::nullopt;
}

std::string tui_prompt(const std::string& label, const std::string& fallback,
                       const InputValidator& validate, const std::string& description) {
    auto screen = ScreenInteractive::FitComponent();
    std::string value = fallback;
    std::string error_msg;
    std::string hint_msg;
    bool cancelled = false;
    bool submitted = false;

    InputOption input_opt;
    input_opt.multiline = false;
    input_opt.placeholder = fallback.empty() ? "Type value..." : fallback;
    input_opt.on_change = [&] {
        error_msg.clear();
        hint_msg.clear();
    };
    input_opt.on_enter = [&] {
        const auto trimmed = trim(value);
        const auto effective = trimmed.empty() ? fallback : trimmed;
        if (effective == "q" && fallback != "q") {
            cancelled = true;
            screen.Exit();
            return;
        }
        try {
            if (validate) validate(effective);
            value = effective;
            submitted = true;
            screen.Exit();
        } catch (const InputCancelled&) {
            cancelled = true;
            screen.Exit();
        } catch (const std::runtime_error& err) {
            error_msg = err.what();
            hint_msg = extract_error_hint(err);
        }
    };

    auto input_comp = Input(&value, input_opt);
    auto renderer = Renderer(input_comp, [&] {
        Elements body;
        body.push_back(hbox({
            text(terminal::supports_unicode() ? "◆ " : "* ") | color(Color::Cyan) | bold,
            text(label) | bold | color(Color::White),
        }));
        if (!description.empty()) {
            auto desc_els = wrapped_paragraph(description, Color::GrayLight, true);
            body.insert(body.end(), desc_els.begin(), desc_els.end());
        }
        body.push_back(separatorEmpty());
        body.push_back(hbox({
            text(terminal::supports_unicode() ? "❯ " : "> ") | color(Color::Cyan) | bold,
            input_comp->Render() | flex,
        }) | borderStyled(active_border_style(), error_msg.empty() ? Color::Cyan : Color::Red));
        if (!error_msg.empty()) {
            body.push_back(hbox({
                text(std::string(terminal::icon_err()) + " ") | color(Color::Red) | bold,
                paragraph(error_msg) | color(Color::Red),
            }));
            if (!hint_msg.empty()) {
                body.push_back(hbox({
                    text(std::string(terminal::icon_hint()) + " Hint: ") | color(Color::Magenta),
                    paragraph(hint_msg) | color(Color::Magenta),
                }));
            }
        }
        body.push_back(text("Enter confirm · Esc cancel") | color(Color::GrayDark));
        return vbox(std::move(body)) | xflex;
    });

    auto root = CatchEvent(renderer, [&](Event event) {
        if (event == Event::Escape || event == Event::CtrlC) {
            cancelled = true;
            screen.Exit();
            return true;
        }
        return false;
    });

    screen.Loop(root);
    if (cancelled || !submitted) {
        throw InputCancelled("Cancelled; project unchanged");
    }
    print_collapsed_answer(label, value.empty() ? "(empty)" : value);
    return value;
}

bool tui_confirm(const std::string& label, bool fallback,
                 const std::string& description, bool danger) {
    auto screen = ScreenInteractive::FitComponent();
    bool selected = fallback;
    bool cancelled = false;
    bool submitted = false;

    const Color accent_color = danger ? Color::Red : Color::Cyan;
    const std::string icon = danger ? terminal::icon_warn() : (terminal::supports_unicode() ? "?" : "?");

    auto yes_btn = Button("Yes", [&] {
        selected = true;
        submitted = true;
        screen.Exit();
    }, ButtonOption::Simple());
    auto no_btn = Button("No", [&] {
        selected = false;
        submitted = true;
        screen.Exit();
    }, ButtonOption::Simple());

    int focused_idx = fallback ? 0 : 1;
    auto buttons = Container::Horizontal({yes_btn, no_btn}, &focused_idx);
    Box yes_box;
    Box no_box;

    auto renderer = Renderer(buttons, [&] {
        const auto pill = [&](const std::string& name, bool is_yes, bool active) {
            Element el = text("  " + name + "  ");
            if (active) {
                el = el | bold | bgcolor(is_yes && danger ? Color::Red : Color::Cyan) | color(Color::Black);
            } else {
                el = el | color(Color::GrayLight);
            }
            return el | borderStyled(active_border_style(), active ? accent_color : Color::GrayDark);
        };

        Elements body;
        body.push_back(hbox({
            text(icon + " ") | color(accent_color) | bold,
            paragraph(label) | bold | color(danger ? Color::RedLight : Color::White),
        }));
        if (!description.empty()) {
            body.push_back(separatorEmpty());
            auto desc_els = wrapped_paragraph(description, danger ? Color::Yellow : Color::GrayLight, !danger);
            body.insert(body.end(), desc_els.begin(), desc_els.end());
        }
        body.push_back(separatorEmpty());
        body.push_back(hbox({
            pill("Yes", true, focused_idx == 0) | reflect(yes_box),
            text("  "),
            pill("No", false, focused_idx == 1) | reflect(no_box),
        }));
        body.push_back(text("←/→ or Tab switch · y/n choose · Enter confirm · Esc cancel") | color(Color::GrayDark));
        return vbox(std::move(body)) | borderStyled(active_border_style(), accent_color) | xflex;
    });

    auto root = CatchEvent(renderer, [&](Event event) {
        if (event.is_mouse() && event.mouse().button == Mouse::Left &&
            event.mouse().motion == Mouse::Pressed) {
            if (yes_box.Contain(event.mouse().x, event.mouse().y)) {
                selected = true;
                submitted = true;
                screen.Exit();
                return true;
            }
            if (no_box.Contain(event.mouse().x, event.mouse().y)) {
                selected = false;
                submitted = true;
                screen.Exit();
                return true;
            }
        }
        if (event == Event::Escape || event == Event::CtrlC || event == Event::Character('q')) {
            cancelled = true;
            screen.Exit();
            return true;
        }
        if (event == Event::Character('y') || event == Event::Character('Y')) {
            selected = true;
            submitted = true;
            screen.Exit();
            return true;
        }
        if (event == Event::Character('n') || event == Event::Character('N')) {
            selected = false;
            submitted = true;
            screen.Exit();
            return true;
        }
        if (event == Event::Tab || event == Event::TabReverse) {
            focused_idx = 1 - focused_idx;
            return true;
        }
        if (event == Event::Return) {
            selected = (focused_idx == 0);
            submitted = true;
            screen.Exit();
            return true;
        }
        return false;
    });

    screen.Loop(root);
    if (cancelled || !submitted) {
        throw InputCancelled("Cancelled; project unchanged");
    }
    print_collapsed_answer(label, selected ? "Yes" : "No");
    return selected;
}

std::string tui_pick(const std::vector<std::string>& items, const std::string& title,
                     std::string query, const std::string& fallback,
                     bool multiple, const InputValidator& validate,
                     const std::map<std::string, std::string>& details,
                     const std::string& description) {
    if (items.empty()) throw CmintError(ErrorCode::NotFound, "No items available: " + title);

    auto screen = ScreenInteractive::FitComponent();
    std::string filter_text = std::move(query);
    bool cancelled = false;
    bool submitted = false;
    std::string result_value;
    std::string error_msg;
    std::string hint_msg;

    std::vector<int> filtered_indices;
    int menu_cursor = 0;
    std::set<int> checked_items;

    if (multiple && !fallback.empty() && fallback != "-") {
        for (const auto& tok : split(fallback, ',')) {
            auto it = std::find(items.begin(), items.end(), tok);
            if (it != items.end()) {
                checked_items.insert(static_cast<int>(it - items.begin()));
            }
        }
    }

    auto rebuild_filter = [&] {
        filtered_indices.clear();
        const auto key = search_key(filter_text);
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (key.empty()) {
                filtered_indices.push_back(static_cast<int>(i));
                continue;
            }
            const auto& item = items[i];
            if (search_key(item).find(key) != std::string::npos ||
                (details.contains(item) && search_key(details.at(item)).find(key) != std::string::npos)) {
                filtered_indices.push_back(static_cast<int>(i));
            }
        }
        if (filtered_indices.empty()) {
            menu_cursor = 0;
        } else {
            menu_cursor = std::clamp(menu_cursor, 0, static_cast<int>(filtered_indices.size()) - 1);
        }
    };

    rebuild_filter();
    if (!multiple && !fallback.empty()) {
        for (std::size_t i = 0; i < filtered_indices.size(); ++i) {
            if (items[static_cast<std::size_t>(filtered_indices[i])] == fallback) {
                menu_cursor = static_cast<int>(i);
                break;
            }
        }
    }

    const bool show_search = items.size() > 6 || !filter_text.empty();
    bool filter_focused = false;

    InputOption search_opt;
    search_opt.multiline = false;
    search_opt.placeholder = "Type to filter...";
    search_opt.on_change = [&] {
        error_msg.clear();
        hint_msg.clear();
        rebuild_filter();
    };
    auto search_input = Input(&filter_text, search_opt);

    auto try_submit = [&] {
        std::string candidate;
        if (multiple) {
            for (int idx : checked_items) {
                if (!candidate.empty()) candidate += ',';
                candidate += items[static_cast<std::size_t>(idx)];
            }
            if (candidate.empty()) candidate = "-";
        } else {
            if (filtered_indices.empty()) {
                error_msg = "No items match '" + filter_text + "'.";
                if (const auto s = suggest_closest_match(items, filter_text)) {
                    hint_msg = "Did you mean '" + *s + "'?";
                } else {
                    hint_msg = "Press Esc or clear the filter to see all options.";
                }
                return;
            }
            candidate = items[static_cast<std::size_t>(filtered_indices[static_cast<std::size_t>(menu_cursor)])];
        }
        try {
            if (validate) validate(candidate);
            result_value = candidate;
            submitted = true;
            screen.Exit();
        } catch (const InputCancelled&) {
            cancelled = true;
            screen.Exit();
        } catch (const std::runtime_error& err) {
            error_msg = err.what();
            hint_msg = extract_error_hint(err);
        }
    };

    const int max_visible_rows = 12;
    auto list_box = Renderer([&] {
        if (filtered_indices.empty()) {
            return text("  (no matching options)") | color(Color::Yellow) | dim;
        }
        const int total = static_cast<int>(filtered_indices.size());
        int start = std::max(0, menu_cursor - max_visible_rows / 2);
        start = std::min(start, std::max(0, total - max_visible_rows));
        const int end = std::min(total, start + max_visible_rows);

        std::size_t max_label = 0;
        for (int row = start; row < end; ++row) {
            max_label = std::max(max_label, items[static_cast<std::size_t>(filtered_indices[static_cast<std::size_t>(row)])].size());
        }
        Elements rows;
        for (int row = start; row < end; ++row) {
            const int item_idx = filtered_indices[static_cast<std::size_t>(row)];
            const auto& item = items[static_cast<std::size_t>(item_idx)];
            const bool is_cur = (row == menu_cursor);
            const bool is_chk = checked_items.contains(item_idx);
            std::string prefix_str;
            if (multiple) {
                prefix_str = is_chk
                    ? (terminal::supports_unicode() ? "◉ " : "[x] ")
                    : (terminal::supports_unicode() ? "◯ " : "[ ] ");
            } else {
                prefix_str = is_cur
                    ? (terminal::supports_unicode() ? "▸ " : "> ")
                    : "  ";
            }
            std::string short_detail;
            if (details.contains(item)) {
                short_detail = details.at(item);
                const auto nl = short_detail.find('\n');
                if (nl != std::string::npos) short_detail = short_detail.substr(0, nl);
            }
            const auto pad = max_label > item.size() ? max_label - item.size() : 0;
            Element line_el = hbox({
                text(prefix_str) | color(is_cur ? Color::Cyan : (is_chk ? Color::Green : Color::GrayDark)),
                text(item) | (is_cur ? bold : nothing) | color(is_cur ? Color::CyanLight : Color::White),
                text(std::string(pad + 2, ' ')),
                short_detail.empty() ? text("") : text(short_detail) | color(Color::GrayLight) | dim,
            });
            if (is_cur) {
                line_el = line_el | bgcolor(Color::RGB(30, 45, 62));
            }
            rows.push_back(std::move(line_el));
        }
        if (total > max_visible_rows) {
            rows.push_back(text("  ... showing " + std::to_string(start + 1) + "-" +
                                std::to_string(end) + " of " + std::to_string(total)) |
                           color(Color::GrayDark));
        }
        return vbox(std::move(rows));
    });

    auto interactive_area = Container::Vertical({search_input});
    auto renderer = Renderer(interactive_area, [&] {
        Elements body;
        body.push_back(hbox({
            text(terminal::supports_unicode() ? "◆ " : "* ") | color(Color::Cyan) | bold,
            text(title) | bold | color(Color::White),
            text("  (" + std::to_string(filtered_indices.size()) + "/" + std::to_string(items.size()) + ")") |
                color(Color::GrayDark),
        }));
        if (!description.empty()) {
            auto desc_els = wrapped_paragraph(description, Color::GrayLight, true);
            body.insert(body.end(), desc_els.begin(), desc_els.end());
        }
        if (show_search || filter_focused) {
            body.push_back(hbox({
                text(terminal::supports_unicode() ? " / " : " / ") | color(filter_focused ? Color::Cyan : Color::GrayDark),
                search_input->Render() | flex,
            }) | borderStyled(active_border_style(), filter_focused ? Color::Cyan : Color::GrayDark));
        }
        body.push_back(list_box->Render() | borderStyled(active_border_style(), Color::Cyan));

        if (!filtered_indices.empty()) {
            const auto& cur_item = items[static_cast<std::size_t>(filtered_indices[static_cast<std::size_t>(menu_cursor)])];
            if (details.contains(cur_item)) {
                auto d_els = wrapped_paragraph(details.at(cur_item), Color::CyanLight, false);
                Elements detail_box;
                detail_box.push_back(text(std::string(terminal::icon_info()) + " " + cur_item) | color(Color::BlueLight) | bold);
                detail_box.insert(detail_box.end(), d_els.begin(), d_els.end());
                body.push_back(vbox(std::move(detail_box)) | color(Color::GrayLight));
            }
        }

        if (!error_msg.empty()) {
            body.push_back(hbox({
                text(std::string(terminal::icon_err()) + " ") | color(Color::Red) | bold,
                paragraph(error_msg) | color(Color::Red),
            }));
            if (!hint_msg.empty()) {
                body.push_back(hbox({
                    text(std::string(terminal::icon_hint()) + " Hint: ") | color(Color::Magenta),
                    paragraph(hint_msg) | color(Color::Magenta),
                }));
            }
        }

        std::string keys = multiple
            ? "↑/↓ move · Space toggle · / filter · Enter confirm · Esc cancel"
            : "↑/↓ move · / filter · Enter confirm · Esc cancel";
        body.push_back(text(keys) | color(Color::GrayDark));
        return vbox(std::move(body)) | xflex;
    });

    auto root = CatchEvent(renderer, [&](Event event) {
        if (event == Event::CtrlC) {
            cancelled = true;
            screen.Exit();
            return true;
        }
        if (event == Event::Escape) {
            if (filter_focused && !filter_text.empty()) {
                filter_text.clear();
                rebuild_filter();
                filter_focused = false;
                return true;
            }
            if (filter_focused) {
                filter_focused = false;
                return true;
            }
            cancelled = true;
            screen.Exit();
            return true;
        }
        if (event.is_mouse()) {
            if (event.mouse().button == Mouse::WheelUp && !filtered_indices.empty()) {
                menu_cursor = std::max(0, menu_cursor - 1);
                return true;
            }
            if (event.mouse().button == Mouse::WheelDown && !filtered_indices.empty()) {
                menu_cursor = std::min(static_cast<int>(filtered_indices.size()) - 1, menu_cursor + 1);
                return true;
            }
        }
        if (!filter_focused) {
            if (event == Event::Character('q')) {
                cancelled = true;
                screen.Exit();
                return true;
            }
            if (event == Event::Character('/')) {
                filter_focused = true;
                search_input->TakeFocus();
                return true;
            }
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                if (!filtered_indices.empty())
                    menu_cursor = (menu_cursor - 1 + static_cast<int>(filtered_indices.size())) %
                                  static_cast<int>(filtered_indices.size());
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                if (!filtered_indices.empty())
                    menu_cursor = (menu_cursor + 1) % static_cast<int>(filtered_indices.size());
                return true;
            }
            if (multiple && event == Event::Character(' ')) {
                if (!filtered_indices.empty()) {
                    const int item_idx = filtered_indices[static_cast<std::size_t>(menu_cursor)];
                    if (!checked_items.erase(item_idx)) checked_items.insert(item_idx);
                }
                return true;
            }
            if (event == Event::Return) {
                try_submit();
                return true;
            }
            return true;
        }
        if (event == Event::ArrowDown) {
            if (!filtered_indices.empty()) {
                menu_cursor = std::min(static_cast<int>(filtered_indices.size()) - 1, menu_cursor + 1);
            }
            return true;
        }
        if (event == Event::ArrowUp) {
            if (!filtered_indices.empty()) {
                menu_cursor = std::max(0, menu_cursor - 1);
            }
            return true;
        }
        if (event == Event::Return) {
            try_submit();
            return true;
        }
        return false;
    });

    screen.Loop(root);
    if (cancelled || !submitted) {
        throw InputCancelled("Cancelled; project unchanged");
    }
    print_collapsed_answer(title, result_value == "-" ? "(none)" : result_value);
    return result_value;
}

void print_review_card(const std::string& title,
                       const std::vector<std::pair<std::string, std::string>>& rows) {
    if (!terminal::use_tui()) {
        std::cout << '\n' << terminal::color(terminal::heading) << title
                  << terminal::color(terminal::reset) << '\n';
        std::size_t max_k = 0;
        for (const auto& [k, _] : rows) max_k = std::max(max_k, k.size());
        for (const auto& [k, v] : rows) {
            std::cout << "  " << terminal::color(terminal::muted) << k
                      << std::string(max_k - k.size() + 2, ' ') << terminal::color(terminal::reset)
                      << v << '\n';
        }
        return;
    }
    std::size_t max_k = 0;
    for (const auto& [k, _] : rows) max_k = std::max(max_k, k.size());
    Elements lines;
    lines.push_back(hbox({
        text(std::string(terminal::icon_info()) + " ") | color(Color::Cyan) | bold,
        text(title) | bold | color(Color::CyanLight),
    }));
    lines.push_back(separator());
    for (const auto& [k, v] : rows) {
        lines.push_back(hbox({
            text(k + std::string(max_k - k.size() + 2, ' ')) | color(Color::GrayLight) | dim,
            text(v) | bold | color(Color::White),
        }));
    }
    auto doc = vbox(std::move(lines)) | borderStyled(active_border_style(), Color::Cyan);
    auto screen = Screen::Create(Dimension::Fit(doc));
    Render(screen, doc);
    std::cout << '\n';
    screen.Print();
    std::cout << '\n' << std::flush;
}

} // namespace cmint::tui
