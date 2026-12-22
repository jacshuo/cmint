#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <iostream>

namespace cmint {
namespace {
thread_local bool g_json_mode = false;

void input_error(const std::string& message, const std::string& hint = {}) {
    std::cout << "  " << terminal::color(terminal::error) << terminal::icon_err() << " Error: " << message
              << terminal::color(terminal::reset) << '\n';
    if (!hint.empty()) {
        std::cout << "  " << terminal::color(terminal::hint) << terminal::icon_hint() << " Hint: " << hint
                  << terminal::color(terminal::reset) << '\n';
    }
    std::cout << "  " << terminal::color(terminal::muted) << "Try again; q cancels."
              << terminal::color(terminal::reset) << '\n';
}

std::string error_hint(const std::runtime_error& error) {
    if (const auto* cm = dynamic_cast<const CmintError*>(&error)) return cm->hint();
    return {};
}
}

void set_json_mode(bool enabled) noexcept {
    g_json_mode = enabled;
}

bool is_json_mode() noexcept {
    return g_json_mode;
}

std::string search_key(std::string text) {
    std::replace(text.begin(), text.end(), '\\', '/');
    for (auto& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

std::vector<std::string> matching(const std::vector<std::string>& items, const std::string& query,
                                  bool exact_first) {
    const auto key = search_key(query);
    std::vector<std::string> paths, names, partial;
    for (const auto& item : items) {
        const auto candidate = search_key(item);
        if (candidate == key) paths.push_back(item);
        if (search_key(fs::path(item).filename().string()) == key) names.push_back(item);
        if (candidate.find(key) != std::string::npos) partial.push_back(item);
    }
    if (exact_first && !paths.empty()) return paths;
    if (exact_first && !names.empty()) return names;
    return partial;
}

std::string pick(const std::vector<std::string>& items, const std::string& title,
                 std::string query, const std::string& fallback, bool multiple,
                 const InputValidator& validate, const std::map<std::string, std::string>& details,
                 const std::string& description) {
    if (items.empty()) throw CmintError(ErrorCode::NotFound, "No items available: " + title);
    if (terminal::use_tui()) {
        return tui::tui_pick(items, title, std::move(query), fallback, multiple, validate, details, description);
    }
    constexpr std::size_t page_size = 12;
    std::size_t page = 0;
    const auto search = [&](const std::string& text, bool exact_first) {
        auto found = matching(items, text, exact_first);
        if (exact_first && !found.empty()) return found;
        const auto key = search_key(text);
        for (const auto& item : items)
            if (details.contains(item) && search_key(details.at(item)).find(key) != std::string::npos &&
                std::find(found.begin(), found.end(), item) == found.end())
                found.push_back(item);
        return found;
    };
    for (;;) {
        const auto matches = search(query, false);
        const auto pages = std::max<std::size_t>(1, (matches.size() + page_size - 1) / page_size);
        page = std::min(page, pages - 1);
        const bool paginated = pages > 1;
        const bool searchable = items.size() > page_size || !query.empty();
        std::cout << '\n' << terminal::color(terminal::heading) << title
                  << terminal::color(terminal::reset);
        if (paginated || !query.empty()) {
            std::cout << " - " << matches.size() << " matches";
            if (paginated) std::cout << "; page " << page + 1 << '/' << pages;
        }
        std::cout << '\n';
        if (!description.empty()) {
            std::cout << "  " << terminal::color(terminal::muted) << description
                      << terminal::color(terminal::reset) << '\n';
        }
        const auto start = page * page_size;
        const auto end = std::min(matches.size(), start + page_size);
        std::size_t max_label = 0;
        for (auto i = start; i < end; ++i)
            if (details.contains(matches[i])) max_label = std::max(max_label, matches[i].size());
        for (auto i = start; i < end; ++i) {
            std::cout << "  " << std::setw(3) << i + 1 << "  " << matches[i];
            if (details.contains(matches[i])) {
                const auto pad = max_label > matches[i].size() ? max_label - matches[i].size() : 0;
                std::cout << std::string(pad + 2, ' ') << details.at(matches[i]);
            }
            std::cout << '\n';
        }
        std::cout << "  Number/name to select";
        if (searchable) std::cout << "; /text to search; / to reset";
        if (paginated) std::cout << "; n/p page";
        std::cout << "; q cancel.\n";
        if (multiple) std::cout << "  Comma-separated numbers/names replace the list; '-' clears.\n";
        const std::string effective_fallback =
            (!query.empty() && !fallback.empty() &&
             std::find(matches.begin(), matches.end(), fallback) == matches.end())
                ? (matches.size() == 1 ? matches.front() : std::string{})
                : fallback;
        const auto typed = prompt(effective_fallback.empty() ? "Select" : "Select [" + effective_fallback + "]", "");
        const auto answer = typed.empty() ? effective_fallback : typed;
        if (paginated && typed == "n") { if (page + 1 < pages) ++page; continue; }
        if (paginated && typed == "p") { if (page > 0) --page; continue; }
        if (typed.starts_with('/')) { query = typed.substr(1); page = 0; continue; }
        if (answer.empty()) {
            input_error(multiple ? "Enter a selection or '-' to clear." : "Enter a number or name to select.");
            continue;
        }
        std::string result, problem, hint;
        const auto tokens = multiple ? split(answer, ',') : std::vector<std::string>{answer};
        for (const auto& token : tokens) {
            std::string selected;
            std::size_t index = 0;
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), index);
            const bool number = !token.empty() && parsed.ec == std::errc{} &&
                                parsed.ptr == token.data() + token.size();
            if (!typed.empty() && number && index > start && index <= end)
                selected = matches[index - 1];
            else if (std::find(items.begin(), items.end(), token) != items.end()) selected = token;
            else if (multiple && token == "-" && tokens.size() == 1) selected = token;
            else {
                if (number) {
                    problem = "Select a number on this page.";
                    if (end > start) {
                        hint = "Valid numbers on this page: " + std::to_string(start + 1) + "-" +
                               std::to_string(end) + ".";
                    }
                } else {
                    const auto found = search(token, true);
                    if (!token.empty() && found.size() == 1) selected = found.front();
                    else if (found.empty()) {
                        problem = "No matches: " + token;
                        if (const auto closest = tui::suggest_closest_match(items, token)) {
                            hint = "Did you mean '" + *closest + "'?";
                        }
                    } else {
                        problem = "Ambiguous selection: " + token;
                        hint = "Narrow down with a more specific name or select a number.";
                        query = token;
                        page = 0;
                    }
                }
            }
            if (!problem.empty()) break;
            if (!result.empty()) result += ',';
            result += selected;
        }
        if (tokens.empty()) problem = "Enter a selection or '-' to clear.";
        if (!problem.empty()) { input_error(problem, hint); continue; }
        try {
            if (validate) validate(result);
            return result;
        } catch (const InputCancelled&) {
            throw;
        } catch (const std::runtime_error& error) {
            input_error(error.what(), error_hint(error));
        }
    }
}

std::string input_value(const std::string& title, const std::string& fallback,
                        const std::vector<std::string>& choices, const InputValidator& validate,
                        bool multiple, const std::optional<std::string>& initial, bool yes,
                        const std::map<std::string, std::string>& details,
                        const std::string& description) {
    const auto checked = [&](const std::string& value) {
        if (validate) validate(value);
        if (!choices.empty()) {
            if (multiple && trim(value) == "-") return;
            const auto items = multiple ? split(value, ',') : std::vector<std::string>{value};
            if (items.empty())
                throw CmintError(ErrorCode::ValidationError, "Invalid selection for " + title + ": empty value");
            for (const auto& item : items) {
                if (std::find(choices.begin(), choices.end(), item) == choices.end()) {
                    const auto closest = tui::suggest_closest_match(choices, item);
                    throw CmintError(ErrorCode::ValidationError,
                                     "Invalid selection for " + title + ": " + item,
                                     closest ? "Did you mean '" + *closest + "'?" : "");
                }
            }
        }
    };
    if (yes) {
        const auto value = initial.value_or(fallback);
        checked(value);
        return value;
    }
    if (initial) {
        try {
            checked(*initial);
            return *initial;
        } catch (const InputCancelled&) {
            throw;
        } catch (const std::runtime_error& error) {
            if (is_json_mode()) throw;
            input_error(error.what(), error_hint(error));
        }
    }
    if (!choices.empty()) return pick(choices, title, "", fallback, multiple, checked, details, description);
    if (terminal::use_tui()) {
        return tui::tui_prompt(title, fallback, checked, description);
    }
    for (;;) {
        const auto value = prompt(title + " (q cancels)", fallback, description);
        try {
            checked(value);
            return value;
        } catch (const InputCancelled&) {
            throw;
        } catch (const std::runtime_error& error) {
            input_error(error.what(), error_hint(error));
        }
    }
}
}
