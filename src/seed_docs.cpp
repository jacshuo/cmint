#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <string>
#include <string_view>

namespace cmint::detail {

std::string normalize_newlines_lf(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
        out.push_back(text[i]);
    }
    return out;
}

bool is_tool_config_seed(std::string_view name) {
    return name == ".clang-tidy" || name == ".clang-format" || name == ".clangd";
}

bool is_legacy_tool_config_seed(std::string_view name, std::string_view existing) {
    const auto normalized = normalize_newlines_lf(existing);
    if (name == ".clangd") {
        return normalized == "CompileFlags:\n  CompilationDatabase: build/local\n" ||
               normalized == "CompileFlags:\n  CompilationDatabase: .\n";
    }
    if (name == ".clang-tidy") {
        return normalized ==
               "Checks: >-\n  -*,\n  clang-analyzer-*,\n  bugprone-*,\n"
               "  -bugprone-exception-escape,\n  performance-*,\n"
               "  portability-*,\n  modernize-use-nullptr,\n  modernize-use-override,\n"
               "  modernize-use-equals-default,\n  readability-braces-around-statements\n"
               "WarningsAsErrors: ''\nHeaderFilterRegex: '.*'\nFormatStyle: file\n"
               "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: '0'\n";
    }
    if (name == ".clang-format") {
        return normalized ==
               "# C++ style: LLVM with four-space indentation.\n"
               "BasedOnStyle: LLVM\nLanguage: Cpp\nStandard: Latest\n"
               "IndentWidth: 4\nTabWidth: 4\nUseTab: Never\nColumnLimit: 100\n"
               "BreakBeforeBraces: Attach\nNamespaceIndentation: None\nAccessModifierOffset: -4\n"
               "PointerAlignment: Left\nReferenceAlignment: Pointer\nDerivePointerAlignment: false\n"
               "AllowShortFunctionsOnASingleLine: Empty\nAllowShortIfStatementsOnASingleLine: Never\n"
               "AllowShortLoopsOnASingleLine: false\nAllowShortBlocksOnASingleLine: Never\n"
               "BinPackArguments: false\nBinPackParameters: false\n"
               "SortIncludes: CaseSensitive\nIncludeBlocks: Regroup\n"
               "IncludeCategories:\n  - Regex: '^\"'\n    Priority: 1\n"
               "  - Regex: '^<'\n    Priority: 2\n"
               "SpaceBeforeParens: ControlStatements\nSpacesInAngles: Never\n"
               "FixNamespaceComments: true\nReflowComments: true\n";
    }
    return false;
}

bool is_legacy_gitignore_seed(std::string_view existing) {
    const auto normalized = normalize_newlines_lf(existing);
    return normalized ==
           "/build/\n/dist/\n/out/\n/vcpkg_installed/\n/vcpkg/\n/CMakeUserPresets.json\n"
           "/compile_commands.json\n/.cmint/local.json\n/.cmint/local-state.json\n"
           "/.cmint/lock/\n/.vscode/\n/.vs/\n/.cache/\n.DS_Store\n*.user\n";
}

Files render_seed_docs(const Json& c) {
    const auto name = c.at("name").get<std::string>();
    const auto ns = c.at("namespace").get<std::string>();
    const auto layout = c.at("layout").get<std::string>();
    const auto standard = std::to_string(c.at("standard").get<int>());
    const auto h = header_extension(c), s = source_extension(c);
    const auto guard_label = header_guard(c) == "pragma" ? "#pragma once" : "#ifndef/#define include guards";
    const auto vcpkg_on = c.at("vcpkg").get<bool>() ? "enabled" : "disabled";
    std::string run_hint;
    if (layout == "library") {
        run_hint = "cmint test                  # Build affected unit tests and run CTest\n"
                   "cmint install               # Build and stage SDK to dist/" + name + " (--prefix <dir>)\n";
    } else {
        run_hint = "cmint run                   # Build affected modules and run executable (-- <args...>)\n"
                   "cmint test                  # Build affected test targets and run CTest\n";
    }
    std::string clone_hint = "cmint doctor                # Check CMake, Ninja, compiler, and vcpkg on this machine\n"
                             "cmint local --yes           # Configure .cmint/local.json & CMakeUserPresets.json (gitignored)\n"
                             "cmint build                 # Configure if needed and incrementally build affected targets\n";
    if (layout != "library") {
        clone_hint += "cmint run                   # Run executable immediately (output under build/local/bin)\n";
    } else {
        clone_hint += "cmint test                  # Run unit tests\n";
    }
    std::string tree_diagram;
    if (layout == "app") {
        tree_diagram = name + "/\n"
            "├── .cmint/             # Managed metadata (commit project.json, state.json, cmake/)\n"
            "├── cmake/User.cmake    # User-owned CMake extension point\n"
            "├── AGENTS.md           # Concise instructions for AI coding agents\n"
            "└── src/main" + s + "       # Application entry point\n";
    } else if (layout == "workspace") {
        tree_diagram = name + "/\n"
            "├── .cmint/                 # Managed metadata (commit project.json, state.json, cmake/)\n"
            "├── cmake/User.cmake        # User-owned CMake extension point\n"
            "├── AGENTS.md               # Concise instructions for AI coding agents\n"
            "├── libraries/\n"
            "│   └── core/               # Logical target 'core' (CMake: " + ns + "_core, alias: " + ns + "::core)\n"
            "│       ├── include/" + ns + "/  # Public headers (+ version" + h + ", export" + h + ")\n"
            "│       └── src/            # Public sources & src/internal/[<kit>/] co-located private files\n"
            "├── apps/                   # Executable targets linking 'core'\n"
            "├── third_party/            # Optional local/vendored dependencies\n"
            "└── tests/                  # Unit test runners\n";
    } else {
        tree_diagram = name + "/\n"
            "├── .cmint/             # Managed metadata (commit project.json, state.json, cmake/)\n"
            "├── cmake/User.cmake    # User-owned CMake extension point\n"
            "├── AGENTS.md           # Concise instructions for AI coding agents\n"
            "├── include/" + ns + "/  # Public headers (+ version" + h + ", export" + h + ")\n"
            "├── src/                # Public sources & src/internal/[<kit>/] co-located private files\n"
            "└── tests/              # Unit test runners\n";
    }
    return {
        {".gitignore", "/build/\n/dist/\n/out/\n/vcpkg_installed/\n/vcpkg/\n/CMakeUserPresets.json\n"
            "/compile_commands.json\n/.cmint/local.json\n/.cmint/local-state.json\n"
            "/.cmint/lock/\n/.cmint/history/\n/.vscode/\n/.vs/\n/.cache/\n/.serena/\n.DS_Store\n*.user\n"},
        {".clang-format", "# C++ style: LLVM with four-space indentation.\n"
            "BasedOnStyle: LLVM\nLanguage: Cpp\nStandard: Latest\n"
            "IndentWidth: 4\nTabWidth: 4\nUseTab: Never\nColumnLimit: 100\n"
            "BreakBeforeBraces: Attach\nNamespaceIndentation: None\nAccessModifierOffset: -4\n"
            "PointerAlignment: Left\nReferenceAlignment: Pointer\nDerivePointerAlignment: false\n"
            "AllowShortFunctionsOnASingleLine: Empty\nAllowShortIfStatementsOnASingleLine: Never\n"
            "AllowShortLoopsOnASingleLine: false\nAllowShortBlocksOnASingleLine: Never\n"
            "BinPackArguments: false\nBinPackParameters: false\n"
            "SortIncludes: CaseSensitive\nIncludeBlocks: Regroup\n"
            "IncludeCategories:\n"
            "  - Regex: '^\"'\n    Priority: 1\n"
            "  - Regex: '^<.*(/|\\.[Hh])'\n    Priority: 2\n"
            "  - Regex: '^<'\n    Priority: 3\n"
            "SpaceBeforeParens: ControlStatements\nSpacesInAngles: Never\n"
            "FixNamespaceComments: true\nReflowComments: true\n"},
        {".clang-tidy", "Checks: >-\n  -*,\n  clang-analyzer-*,\n  bugprone-*,\n"
            "  -bugprone-exception-escape,\n  -bugprone-easily-swappable-parameters,\n"
            "  performance-*,\n"
            "  portability-*,\n  modernize-use-nullptr,\n  modernize-use-override,\n"
            "  modernize-use-equals-default,\n  readability-braces-around-statements\n"
            "WarningsAsErrors: ''\nHeaderFilterRegex: '.*'\nFormatStyle: file\n"
            "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: '0'\n"},
        {".clangd", "CompileFlags:\n  CompilationDatabase: .\n"
            "Style:\n"
            "  AngledHeaders:\n"
            "    - '(.*/)?third_party/.*'\n"
            "    - '(.*/)?vcpkg_installed/.*'\n"
            "    - '(.*/)?_deps/.*'\n"
            "    - '(.*/)?_vendor/.*'\n"
            "Diagnostics:\n"
            "  UnusedIncludes: Strict\n"},
        {"cmake/User.cmake", "# User-owned CMake extension point; cmint never overwrites this file.\n"
            "# Included after generated targets for custom compile flags, install rules, or extra CMake logic.\n"
            "# Prefer `cmint add file` to register regular project source files.\n"},
        {"AGENTS.md", "# AGENTS.md\n\n"
            "C++" + standard + " project `" + name + "` (`layout: " + layout + "`, `namespace: " + ns +
            "`, files: `" + h + "`/`" + s + "`, guards: `" + guard_label + "`, vcpkg: `" + vcpkg_on + "`) managed by `cmint`.\n\n"
            "## Ownership Boundaries\n"
            "- Never hand-edit `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, or anything under `.cmint/` (overwritten automatically).\n"
            "- Put custom CMake logic in `cmake/User.cmake`. Edit business code normally.\n"
            "- Run `cmint local --yes --json` first if `.cmint/local.json` or `CMakeUserPresets.json` is missing after cloning.\n\n"
            "## Directory & Target Model\n"
            "- Hierarchy: `workspace` -> `target` (`libraries/<name>/`, `apps/<name>/`) -> `kit` (cohesive directory + sub-namespace).\n"
            "- Logical vs CMake names: libraries use short logical names (`core`, `net`) matching `libraries/<name>/`, while CMake target/artifact names are prefixed (`" + ns + "_core`, `" + ns + "_net`) with alias `" + ns + "::core` / `" + ns + "::net`.\n"
            "- Visibility layout (strict): `public` splits `<root>include/<prefix>/[<kit>/]` and `<root>src/[<kit>/]`; `internal` co-locates headers and sources inside `<root>src/internal/[<kit>/]` (executables use `<root>src/[<kit>/]`).\n"
            "- Include style: use `\"...\"` for all project-owned headers and `<...>` for standard library and third-party headers (enforced by `.clangd` and grouped by `.clang-format`).\n\n"
            "## Inspect First\n"
            "- Structure & graph: `cmint tree --json` (or `cmint show`) before reading source trees.\n"
            "- Paginated lookup: `cmint list target|kit|class|file|test --json` (also `cmint deps list --json`, `cmint vendor list --json`).\n\n"
            "## CLI Mutations (`--yes --json`)\n"
            "- Preview any mutation with `--dry-run --json`. Explicit edit flags never prompt for untouched fields.\n"
            "- Targets/kits/classes/files/tests: `cmint add|edit|remove <entity> <names...> --yes --json` (`--template`, `--split-template`, `--framework catch2|gtest`).\n"
            "- Renames under `--yes`: pass `--namespace <new_ns>` with `--name <new>` on `edit target|kit` to also rename namespaces, include paths, and `EXPORT`/`VERSION` macros.\n"
            "- Forced removal: `cmint remove <target|kit|file> <names...> --force --yes --json` auto-unlinks dependents, drops owning class / `.tpp`, and bypasses `#include` checks.\n"
            "- Target build/runtime flags (including unit test runners): `cmint edit target <name> --add-define 'win:NOMINMAX' --assets assets --pch '<vector>' --unity-build true --yes --json`.\n"
            "- Dependencies (`deps` vs `vendor`): use `cmint deps add <port> --target|--kit <x> --yes --json` for vcpkg (`public` kits default to `PUBLIC`; add `catch2`/`gtest` before `add test --framework`), and `cmint vendor add <name> --type SHARED|STATIC|INTERFACE|CMAKE|PREFIX ... --yes --json` for local/prebuilt/SDK libs (`vendor remove --delete-files` only deletes `cmint`-copied unshared dirs).\n\n"
            "## Build, Test & Sync\n"
            "- Incremental build/test/run: `cmint build` (`-t <target>`, `--all`, `--fresh`), `cmint test [--name <test> --yes]`, `cmint run [target] [-- <args...>]`.\n"
            "- After creating, moving, or deleting `.h*`/`.c*`/`.tpp`/`.inl`/`.ipp` files directly on disk, run `cmint status --sync --yes --json`.\n"
            "- Upgrade managed files and unmodified tool configs (`.clang-tidy`, `.clang-format`, `.clangd`) after upgrading `cmint`: `cmint refresh --json` (pass `--force --yes` to reset customized tool configs).\n"
            "- Audit & rollback (last 10 ops): `cmint undo --list --json`, `cmint undo [--force] --json`, `cmint redo [--force] --json`.\n"
            "- Never run `cmint eject` unless the user explicitly asks to detach from `cmint` (irreversible; deletes `.cmint/` including undo/redo history and cannot be undone).\n"},
        {"README.md", "# " + name + "\n\n"
            "C++ project managed by **cmint** (standard CMake + Ninja + optional vcpkg).\n\n"
            "- **Layout**: `" + layout + "` | **Namespace**: `" + ns + "` | **Standard**: `C++" + standard +
            "` | **Extensions**: `" + h + "` / `" + s + "` | **Header Guard**: `" + guard_label + "`\n\n"
            "## Quick Start & Onboarding\n\n"
            "Requires CMake 3.28+, Ninja, and a C++ compiler. All `cmint` commands work from the project root or **any subdirectory** (pass `-C <path>` when operating from outside).\n\n"
            "### 1. Run Right Away (Freshly Created Project)\n\n"
            "```sh\n" + run_hint + "cmint tree                  # Inspect live UML targets, kits, classes, and dependencies\n```\n\n"
            "### 2. Team Onboarding (After `git clone` on a New Machine)\n\n"
            "```sh\n" + clone_hint + "```\n\n"
            "> Executables are built under `build/local/bin`. Machine-local toolchain files (`.cmint/local.json`, `CMakeUserPresets.json`) stay Git-ignored.\n\n"
            "### 3. Project Directory Map\n\n"
            "```text\n" + tree_diagram + "```\n\n"
            "Daily maintenance commands:\n\n"
            "```sh\n"
            "cmint status                # Check for untracked/missing files, missing local setup, or unlinked deps\n"
            "cmint status --sync         # Register manually added files and prune deleted entries\n"
            "cmint refresh               # Upgrade managed files and unmodified tool configs to latest cmint defaults\n"
            "cmint undo --list           # Inspect the last 10 recorded operations (interactive FTXUI, or --json)\n"
            "cmint undo [--force]        # Undo the most recent operation (--force overwrites local edits)\n"
            "cmint redo [--force]        # Redo a previously undone operation\n"
            "cmint clean                 # Remove build/ and compile_commands.json (--all also cleans vcpkg_installed/)\n"
            "cmint install               # Incrementally build and install artifacts to dist/" + name + " (or --prefix <dir>)\n"
            "cmint ci init               # Generate GitHub Actions cross-platform CI workflow\n"
            "cmint eject --dry-run       # Preview detaching from cmint into a 100% standalone CMake project\n"
            "```\n\n"
            "AI coding agents can follow [`AGENTS.md`](./AGENTS.md) directly (`cmint tree --json`, `--yes --dry-run --json`, `cmint status --sync --yes --json`).\n\n"
            R"(## Build & Run Workflow

`cmint build`, `cmint run`, and `cmint test` inspect `.cmint/local-state.json` and only reconfigure or rebuild affected modules (`--fresh` forces a clean `cmake --fresh` rebuild; repeated `cmint build` with no source changes reports `Already up to date.`):

```sh
cmint build                 # Incremental build of affected non-test targets
cmint build -t <target>     # Build only specific target(s) and their dependencies
cmint build --all           # Also build affected unit test runners
cmint build --fresh         # Force fresh CMake configure and clean rebuild
cmint configure [--fresh]   # Refresh CMake configuration and compile_commands.json
cmint run -- --help         # Forward arguments verbatim after '--'
```

## Architecture and dependency inspection

```sh
# Print the UML architecture and dependency diagram from project metadata.
cmint tree
# Include registered source files, or focus on a specific target / kit / file.
cmint tree --files
cmint tree --target <target>
cmint tree --kit <kit>
cmint tree --file <file>
# Dump the ASCII diagram directly to a file, or export the relationship graph as JSON.
cmint tree -o architecture-depmap.txt
cmint tree --json
```

## Targets, kits, classes, and files

```sh
# Add a library (STATIC, SHARED, INTERFACE) or executable target interactively (with optional macro editor).
cmint add target networking
# Add a kit (module directory) or persistent template kit (--template: classes default to templates).
cmint add kit http
# Add a class (PascalCase name -> snake_case files); --template supports --template-params and --split-template (.tpp).
cmint add class HttpClient
# Convert a class between template and non-template, or rename it with its files/guards/references.
cmint edit class HttpClient --name Client --yes
# Rename a target together with its namespace, include/<prefix>/, and EXPORT/VERSION macros.
cmint edit target networking --name transport --namespace demo::transport --yes
# Rename a registered source file ()" + h + "/" + s + R"(/.tpp/.inl/.ipp) and update CMake and direct #includes.
cmint edit file )" + (layout == "app" ? std::string("main") : std::string("core_lib")) + s + " --name greeting" + s + R"( --yes
# Preview structural removals before writing changes (supports batch names and --force).
cmint remove class Client --dry-run
cmint remove file old_a)" + h + " old_b" + s + R"( --yes --force
```

For scripted or AI agent use, pass `--yes`, `--dry-run`, `--force` (on `remove`, auto-unlinks
dependent targets/kits, removes dependent tests or owning classes/`.tpp` splits, and bypasses
dangling `#include` checks after printing diagnostics), and `--json` (structured success/error JSON).
Explicit edit flags skip prompts for untouched fields. Both `add` and `remove` accept multiple
space- or comma-separated names in one atomic transaction (`target`, `kit`, `class`, `file`, `test`,
plus `deps remove` and `vendor remove`). Target build flags (`--defines`, `--pch`, `--unity-build`,
`--compile-options`, etc.) also work on unit test runners via `cmint edit target <runner>`. Macros support
platform/config prefixes (`win:`, `macos:`, `linux:`, `unix:`, `debug:`, `release:`),
per-macro visibility prefixes (`PUBLIC:`/`PRIVATE:`), and quoted string values (e.g.
`APP_CHANNEL="dev"`). Use `cmint ci init` to generate a GitHub Actions workflow.
Run `cmint <command> --help` for full option lists.

- **Browse & filter**: `cmint list target|kit|class|file|test` supports `--filter TEXT`,
  `--target NAME`, `--kit NAME`, `--page N`, `--all`, and `--json`.
- **Interactive prompts**: lists show up to 12 rows per page (`/text` filters, `/` resets,
  `n`/`p` pages, comma-separated items for multi-select, `-` clears, `q` cancels).
- **Generated headers**: each library target (`STATIC`/`SHARED`/`INTERFACE`) automatically
  generates and installs `<include_prefix>/version)" + h + R"(` (version macros + `constexpr` constants),
  and `STATIC`/`SHARED` targets also generate `<include_prefix>/export)" + h + R"(`.
- **Source style**: new headers inherit this project's `headerGuard` setting (`guard` for
  `#ifndef/#define` or `pragma` for `#pragma once`). Switch it anytime with
  `cmint set header-guard pragma` (add `--migrate` to convert existing tracked headers too).
  `#include` directives use `"..."` for all project-owned headers and `<...>` for standard
  library and external/third-party headers, configured in `.clangd` (`Style.AngledHeaders`) and
  grouped by `.clang-format` (`IncludeCategories`).
- **Safe renames**: rename or remove registered files, classes, kits, and targets via
  `cmint edit` / `cmint remove` so CMake lists, `#include` paths, PCH entries, and `CMINT_*` include
  guards stay synchronized. Class/namespace renames operate on identifier tokens in
  registered sources (skipping comments, literals, and include paths); review `git diff`
  after large refactors.

## Managed tests

```sh
cmint set tests true        # Enable managed CTest targets
# Add Catch2/GTest dependency first when using --framework catch2|gtest:
cmint deps add catch2 --no-install --yes
cmint add test my-unit --target core --type unit --framework catch2 --yes
cmint list test             # List configured tests
cmint edit test <name> --enabled false --timeout 60 --yes
cmint edit test <name> --args '["--check","hello world"]' --yes
cmint edit test <name> --enabled true --yes
cmint test --name <name> --yes
cmint test --select         # Pick one enabled test interactively
cmint test --fresh          # Force clean configure before building and running tests
cmint remove test <name> --dry-run
```

Libraries default to `--type unit` (a standalone runner executable in `tests/<name>/src`
linked to the tested library). Executables default to `--type command` (runs the built
binary and checks its exit status). Timeout is `1..86400` seconds (default `30`); `--args`
takes a JSON string array (`[]` clears). Unit test runners are never installed, and test-only
vcpkg dependencies never leak into installed `PackageConfig.cmake`.

## Dependencies (vcpkg)

```sh
# Add a vcpkg port, link it to target(s)/kit(s) (public kits default to PUBLIC), and install/build:
cmint deps add fmt
cmint deps add "spdlog[fmt]" --target <target> --scope PUBLIC
# Inspect the dependency graph (supports --filter, --target, --kit, --json).
cmint deps list
# Interactively or directly edit target/kit links, visibility, features, or CMake mapping.
cmint deps edit fmt
# Remove a port and unlink it from all targets and kits.
cmint deps remove fmt
# Configure this machine's vcpkg checkout and pin its commit as the team baseline.
cmint local --vcpkg-root /path/to/vcpkg
cmint baseline
```

If saving succeeds while auto-install fails, your dependency config stays saved (with a warning and
`"installed": false` in `--json`). Use `--no-install` on `deps add/edit/remove` to update metadata
without running CMake/vcpkg immediately. Use `--package` and `--targets` (plus `--mode CONFIG|MODULE`)
for ports without a built-in CMake mapping, or `--package -` for a manifest-only dependency.

## Local and prebuilt libraries (`vendor`)

Use `cmint vendor` (separate from `cmint deps` for vcpkg) to integrate non-vcpkg external
libraries — prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a` + headers), local header-only
SDKs (`INTERFACE`), local CMake subdirectories (`CMAKE` via `add_subdirectory`), or installed
`Config.cmake` SDK prefixes (`PREFIX`). Works with or without vcpkg, and stays standalone after `cmint eject`:

```sh
# Guided interactive wizard (default CMake target: vendor::<name>, <name>::<name> for CMAKE, or <pkg>::core for PREFIX).
cmint vendor add
# Prebuilt Windows DLL + import lib (--copy copies external paths into third_party/<name>/ and wires POST_BUILD DLL copy + install).
cmint vendor add foo --type SHARED --include ../foo/include \
  --lib win:../foo/lib/foo.lib --dll win:../foo/bin/foo.dll --copy --target <target> --yes
# Header-only SDK, local CMake subdir, or installed Config.cmake SDK prefix.
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add mysdk --type PREFIX --prefix ../dist/mysdk --package mysdk --cmake-target mysdk::core --copy --yes
# Inspect, interactively edit paths/links/visibility, or remove (--delete-files cleans cmint-copied unshared third_party/<name>/).
cmint vendor list
cmint vendor edit foo
cmint vendor remove foo --delete-files --yes
```

## Formatting, linting, and local toolchain

```sh
cmint format                # Format registered sources with clang-format
cmint format --check        # Verify formatting without modifying files
cmint lint                  # Build local targets and analyze them with clang-tidy
```

Customize `.clang-format` and `.clang-tidy` as needed; `cmint lint` never modifies source
files. Local toolchain options in `cmint local`:

- `--build-type Debug|Release|RelWithDebInfo|MinSizeRel`
- `--launcher auto|ccache|sccache|off` (compiler cache)
- `--sanitizer none|address|thread` (Unix only, checked at configure time)
- `--lto on|off` (opt-in and compiler-checked)

## Metadata and ownership

Commit `.cmint/project.json`, `.cmint/state.json`, `.cmint/README.md`, and
`.cmint/cmake/` together. Do not manually edit or delete managed CMake, preset, or
metadata files; manual edits to managed build files are overwritten on the next update.

User-owned files (never overwritten by cmint): business source files, `README.md`, `AGENTS.md`,
`cmake/User.cmake`, `.clang-format`, `.clang-tidy`, and `.clangd`. Run `cmint refresh` after
upgrading `cmint` to regenerate managed files and migrate unmodified legacy tool configs
(pass `--force` to reset customized or missing `.clang-format`, `.clang-tidy`, `.clangd`).
Machine-local files (`CMakeUserPresets.json`, `compile_commands.json`, `.cmint/local.json`,
`.cmint/local-state.json`, `.cmint/history/`, `.vscode/`, `.serena/`) remain Git-ignored.

To detach from cmint permanently, run `cmint eject --yes` (relocates `.cmint/cmake/` into
`cmake/`, strips generated banners, and deletes `.cmint/` including undo/redo history so standard
`cmake --preset` builds work standalone). **Warning**: `eject` is irreversible and cannot be undone
with `cmint undo`.

## Editor and debugging

Open the folder in VS Code, install the recommended extensions, and select the `local`
CMake preset (run `cmint local --yes` if local files were skipped after cloning).
Both F5 and CMake Tools debugging auto-detect your local debugger and launch `cppvsdbg` on Windows, `CodeLLDB` / `LLDB DAP` on macOS, or `GDB` on Linux (with upfront warnings if none is ready).
`cmint configure`, `cmint build`, `cmint test`, and VS Code tasks keep root
`compile_commands.json` synchronized for `.clangd` and IntelliSense. If using plain CMake
directly, run `cmint sync` after configuring.
)"}
    };
}

} // namespace cmint::detail
