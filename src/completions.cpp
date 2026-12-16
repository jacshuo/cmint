#include "cli_internal.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace cmint::cli_detail {

namespace {

std::vector<const CLI::App*> public_subcommands(const CLI::App& cmd) {
    return cmd.get_subcommands([](const CLI::App* child) { return !child->get_group().empty(); });
}

std::vector<std::string> option_flags(const CLI::App& cmd) {
    std::vector<std::string> flags;
    for (const auto* opt : cmd.get_options()) {
        for (const auto& s : opt->get_snames()) flags.push_back("-" + s);
        for (const auto& l : opt->get_lnames()) flags.push_back("--" + l);
    }
    return flags;
}

std::string join_words(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& w : words) {
        if (!out.empty()) out += ' ';
        out += w;
    }
    return out;
}

std::string escape_single_quotes(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch == '\'') out += "'\\''";
        else if (ch == '\n' || ch == '\r') out += ' ';
        else out += ch;
    }
    return out;
}

} // namespace

void print_completion(const CLI::App& app, const std::string& shell) {
    const auto top_cmds = public_subcommands(app);
    std::vector<std::string> top_names;
    for (const auto* cmd : top_cmds) top_names.push_back(cmd->get_name());
    const auto root_flags = option_flags(app);

    if (shell == "bash") {
        std::cout << "# cmint bash completion (eval \"$(cmint completion bash)\")\n"
                     "_cmint_completions() {\n"
                     "    local cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
                     "    local cmd=\"${COMP_WORDS[1]:-}\"\n"
                     "    local sub=\"${COMP_WORDS[2]:-}\"\n"
                     "    if [[ $COMP_CWORD -eq 1 ]]; then\n"
                     "        COMPREPLY=( $(compgen -W \"" << join_words(top_names) << ' ' << join_words(root_flags) << "\" -- \"$cur\") )\n"
                     "        return 0\n"
                     "    fi\n"
                     "    case \"$cmd\" in\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            const auto flags = option_flags(*cmd);
            std::cout << "        " << cmd->get_name() << ")\n";
            if (!children.empty()) {
                std::vector<std::string> child_names;
                for (const auto* child : children) child_names.push_back(child->get_name());
                std::cout << "            if [[ $COMP_CWORD -eq 2 ]]; then\n"
                             "                COMPREPLY=( $(compgen -W \"" << join_words(child_names) << ' ' << join_words(flags) << "\" -- \"$cur\") )\n"
                             "                return 0\n"
                             "            fi\n"
                             "            case \"$sub\" in\n";
                for (const auto* child : children) {
                    std::cout << "                " << child->get_name() << ") COMPREPLY=( $(compgen -W \""
                              << join_words(option_flags(*child)) << "\" -- \"$cur\") ) ;;\n";
                }
                std::cout << "            esac\n";
            } else if (cmd->get_name() == "completion") {
                std::cout << "            if [[ $COMP_CWORD -eq 2 ]]; then\n"
                             "                COMPREPLY=( $(compgen -W \"bash zsh fish powershell\" -- \"$cur\") )\n"
                             "            else\n"
                             "                COMPREPLY=( $(compgen -W \"" << join_words(flags) << "\" -- \"$cur\") )\n"
                             "            fi\n";
            } else if (cmd->get_name() == "help") {
                std::cout << "            COMPREPLY=( $(compgen -W \"" << join_words(top_names) << "\" -- \"$cur\") )\n";
            } else {
                std::cout << "            COMPREPLY=( $(compgen -W \"" << join_words(flags) << "\" -- \"$cur\") )\n";
            }
            std::cout << "            ;;\n";
        }
        std::cout << "    esac\n"
                     "}\n"
                     "complete -o default -F _cmint_completions cmint\n";
        return;
    }

    if (shell == "zsh") {
        std::cout << "#compdef cmint\n"
                     "# cmint zsh completion (eval \"$(cmint completion zsh)\")\n"
                     "_cmint() {\n"
                     "    local -a commands subcommands opts\n"
                     "    if (( CURRENT == 2 )); then\n"
                     "        commands=(\n";
        for (const auto* cmd : top_cmds) {
            std::cout << "            '" << cmd->get_name() << ':' << escape_single_quotes(cmd->get_description()) << "'\n";
        }
        std::cout << "        )\n"
                     "        _describe -t commands 'cmint command' commands\n"
                     "        return\n"
                     "    fi\n"
                     "    case \"${words[2]}\" in\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            const auto flags = option_flags(*cmd);
            std::cout << "        " << cmd->get_name() << ")\n";
            if (!children.empty()) {
                std::cout << "            if (( CURRENT == 3 )); then\n"
                             "                subcommands=(\n";
                for (const auto* child : children) {
                    std::cout << "                    '" << child->get_name() << ':' << escape_single_quotes(child->get_description()) << "'\n";
                }
                std::cout << "                )\n"
                             "                _describe -t subcommands 'subcommand' subcommands\n";
                if (!flags.empty()) {
                    std::cout << "                if [[ \"${words[3]}\" == -* ]]; then opts=(" << join_words(flags)
                              << "); compadd -- $opts; fi\n";
                }
                std::cout << "                return\n"
                             "            fi\n"
                             "            case \"${words[3]}\" in\n";
                for (const auto* child : children) {
                    std::cout << "                " << child->get_name()
                              << ") if [[ \"${words[CURRENT]}\" == -* ]]; then opts=("
                              << join_words(option_flags(*child))
                              << "); compadd -- $opts; else _files; fi ;;\n";
                }
                std::cout << "            esac\n";
            } else if (cmd->get_name() == "completion") {
                std::cout << "            if (( CURRENT == 3 )); then compadd -- bash zsh fish powershell; return; fi\n";
            } else if (cmd->get_name() == "help") {
                std::cout << "            compadd -- " << join_words(top_names) << "\n";
            } else {
                std::cout << "            if [[ \"${words[CURRENT]}\" == -* ]]; then opts=(" << join_words(flags)
                          << "); compadd -- $opts; else _files; fi\n";
            }
            std::cout << "            ;;\n";
        }
        std::cout << "    esac\n"
                     "}\n"
                     "if (( $+functions[compdef] )); then compdef _cmint cmint; fi\n";
        return;
    }

    if (shell == "fish") {
        std::cout << "# cmint fish completion (cmint completion fish | source)\n"
                     "complete -c cmint -e\n";
        std::vector<std::string> parent_cmds;
        for (const auto* cmd : top_cmds) {
            if (!public_subcommands(*cmd).empty()) parent_cmds.push_back(cmd->get_name());
        }
        auto emit_fish_opts = [&](const CLI::App& target_cmd, const std::string& cond) {
            for (const auto* opt : target_cmd.get_options()) {
                const auto desc = escape_single_quotes(opt->get_description());
                for (const auto& s : opt->get_snames()) {
                    if (s.size() == 1) {
                        std::cout << "complete -c cmint -n '" << cond << "' -s '" << s
                                  << "' -d '" << desc << "'\n";
                    }
                }
                for (const auto& l : opt->get_lnames()) {
                    std::cout << "complete -c cmint -n '" << cond << "' -l '" << l
                              << "' -d '" << desc << "'\n";
                }
            }
        };
        const std::string not_parent = parent_cmds.empty()
            ? std::string{}
            : ("; and not __fish_seen_subcommand_from " + join_words(parent_cmds));
        for (const auto* cmd : top_cmds) {
            std::cout << "complete -c cmint -n '__fish_use_subcommand' -a '" << cmd->get_name()
                      << "' -d '" << escape_single_quotes(cmd->get_description()) << "'\n";
            const auto children = public_subcommands(*cmd);
            if (!children.empty()) {
                std::vector<std::string> exclusions;
                for (const auto* child : children) exclusions.push_back(child->get_name());
                for (const auto& p : parent_cmds) {
                    if (p != cmd->get_name() &&
                        std::find(exclusions.begin(), exclusions.end(), p) == exclusions.end())
                        exclusions.push_back(p);
                }
                const auto no_child = "__fish_seen_subcommand_from " + cmd->get_name() +
                                      "; and not __fish_seen_subcommand_from " + join_words(exclusions);
                emit_fish_opts(*cmd, no_child);
                std::string not_other_parents;
                std::vector<std::string> other_parents;
                for (const auto& p : parent_cmds) {
                    if (p != cmd->get_name()) other_parents.push_back(p);
                }
                if (!other_parents.empty()) {
                    not_other_parents = "; and not __fish_seen_subcommand_from " + join_words(other_parents);
                }
                for (const auto* child : children) {
                    std::cout << "complete -c cmint -n '" << no_child << "' -a '" << child->get_name()
                              << "' -d '" << escape_single_quotes(child->get_description()) << "'\n";
                    const auto child_cond = "__fish_seen_subcommand_from " + cmd->get_name() +
                                            "; and __fish_seen_subcommand_from " + child->get_name() +
                                            (std::find(other_parents.begin(), other_parents.end(), child->get_name()) == other_parents.end()
                                                ? not_other_parents : std::string());
                    emit_fish_opts(*child, child_cond);
                }
            } else if (cmd->get_name() == "completion") {
                const auto cond = "__fish_seen_subcommand_from completion" + not_parent;
                std::cout << "complete -c cmint -n '" << cond << "' -a 'bash zsh fish powershell'\n";
                emit_fish_opts(*cmd, cond);
            } else {
                emit_fish_opts(*cmd, "__fish_seen_subcommand_from " + cmd->get_name() + not_parent);
            }
        }
        return;
    }

    if (shell == "powershell") {
        std::cout << "# cmint PowerShell completion (cmint completion powershell | Out-String | Invoke-Expression)\n"
                     "Register-ArgumentCompleter -Native -CommandName cmint, cmint.exe -ScriptBlock {\n"
                     "    param($wordToComplete, $commandAst, $cursorPosition)\n"
                     "    $tokens = @($commandAst.CommandElements | ForEach-Object { $_.Extent.Text })\n"
                     "    $rootOpts = @(";
        for (std::size_t i = 0; i < root_flags.size(); ++i) {
            if (i) std::cout << ", ";
            std::cout << "'" << root_flags[i] << "'";
        }
        std::cout << ")\n"
                     "    $top = @(";
        for (std::size_t i = 0; i < top_names.size(); ++i) {
            if (i) std::cout << ", ";
            std::cout << "'" << top_names[i] << "'";
        }
        std::cout << ")\n"
                     "    $subs = @{\n";
        for (const auto* cmd : top_cmds) {
            const auto children = public_subcommands(*cmd);
            if (!children.empty()) {
                std::cout << "        '" << cmd->get_name() << "' = @(";
                for (std::size_t i = 0; i < children.size(); ++i) {
                    if (i) std::cout << ", ";
                    std::cout << "'" << children[i]->get_name() << "'";
                }
                std::cout << ")\n";
            }
        }
        std::cout << "        'completion' = @('bash', 'zsh', 'fish', 'powershell')\n"
                     "        'help' = $top\n"
                     "    }\n"
                     "    $opts = @{\n";
        for (const auto* cmd : top_cmds) {
            const auto flags = option_flags(*cmd);
            std::cout << "        '" << cmd->get_name() << "' = @(";
            for (std::size_t i = 0; i < flags.size(); ++i) {
                if (i) std::cout << ", ";
                std::cout << "'" << flags[i] << "'";
            }
            std::cout << ")\n";
            for (const auto* child : public_subcommands(*cmd)) {
                const auto cflags = option_flags(*child);
                std::cout << "        '" << cmd->get_name() << ' ' << child->get_name() << "' = @(";
                for (std::size_t i = 0; i < cflags.size(); ++i) {
                    if (i) std::cout << ", ";
                    std::cout << "'" << cflags[i] << "'";
                }
                std::cout << ")\n";
            }
        }
        std::cout << "    }\n"
                     "    $candidates = @()\n"
                     "    if ($tokens.Count -le 1 -or ($tokens.Count -eq 2 -and $wordToComplete -ne '')) {\n"
                     "        $candidates = $top + $rootOpts\n"
                     "    } else {\n"
                     "        $cmd = $tokens[1]\n"
                     "        if ($tokens.Count -eq 2 -or ($tokens.Count -eq 3 -and $wordToComplete -ne '')) {\n"
                     "            if ($subs.ContainsKey($cmd)) { $candidates += $subs[$cmd] }\n"
                     "            if ($opts.ContainsKey($cmd)) { $candidates += $opts[$cmd] }\n"
                     "        } else {\n"
                     "            $key = \"$cmd $($tokens[2])\"\n"
                     "            if ($opts.ContainsKey($key)) { $candidates = $opts[$key] }\n"
                     "            elseif ($opts.ContainsKey($cmd)) { $candidates = $opts[$cmd] }\n"
                     "        }\n"
                     "    }\n"
                     "    $candidates | Where-Object { $_ -like \"$wordToComplete*\" } | ForEach-Object {\n"
                     "        [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_)\n"
                     "    }\n"
                     "}\n";
        return;
    }

    throw std::runtime_error("Unsupported shell: " + shell + " (expected bash, zsh, fish, or powershell)");
}

} // namespace cmint::cli_detail
