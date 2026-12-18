#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <string>

namespace cmint::detail {

Files render_seed_docs(const Json& c) {
    const auto ns = c.at("namespace").get<std::string>();
    const auto layout = c.at("layout").get<std::string>();
    const auto h = header_extension(c), s = source_extension(c);
    const auto guard_label = header_guard(c) == "pragma" ? "#pragma once" : "#ifndef/#define include guards";
    return {
        {".gitignore", "/build/\n/dist/\n/out/\n/vcpkg_installed/\n/vcpkg/\n/CMakeUserPresets.json\n"
            "/compile_commands.json\n/.cmint/local.json\n/.cmint/local-state.json\n"
            "/.cmint/lock/\n/.vscode/\n/.vs/\n/.cache/\n.DS_Store\n*.user\n"},
        {".clang-format", "# C++ style: LLVM with four-space indentation.\n"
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
            "FixNamespaceComments: true\nReflowComments: true\n"},
        {".clang-tidy", "Checks: >-\n  -*,\n  clang-analyzer-*,\n  bugprone-*,\n"
            "  -bugprone-exception-escape,\n  performance-*,\n"
            "  portability-*,\n  modernize-use-nullptr,\n  modernize-use-override,\n"
            "  modernize-use-equals-default,\n  readability-braces-around-statements\n"
            "WarningsAsErrors: ''\nHeaderFilterRegex: '.*'\nFormatStyle: file\n"
            "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: '0'\n"},
        {".clangd", "CompileFlags:\n  CompilationDatabase: .\n"},
        {"cmake/User.cmake", "# User-owned CMake extension point; cmint never overwrites this file.\n"
            "# Included after generated targets for custom compile flags, install rules, or extra CMake logic.\n"
            "# Prefer `cmint add file` to register regular project source files.\n"},
        {"AGENTS.md", "# AGENTS.md\n\n"
            "This C++ project is managed by `cmint` (standard CMake + Ninja + vcpkg).\n\n"
            "## Rules\n\n"
            "1. **Do not hand-edit managed build files**: never edit `CMakeLists.txt`, `CMakePresets.json`, "
            "`vcpkg.json`, or anything under `.cmint/`. Put custom CMake logic in `cmake/User.cmake`.\n"
            "2. **Inspect structure first**: run `cmint tree` (or `cmint tree --json`) before reading files.\n"
            "3. **Use CLI mutations**: add/edit/remove dependencies, vendors, targets, kits, classes, and tests with `--yes --json`:\n"
            "   - `cmint deps add <port> --target <target> --yes --json` (vcpkg packages)\n"
            "   - `cmint vendor add <name> --type SHARED|STATIC|INTERFACE|CMAKE|PREFIX ... --yes --json` (local/prebuilt/SDK libs)\n"
            "   - `cmint add target|kit|class|test <name> --yes --json` (`--template`, `--split-template`, `--framework catch2|gtest`)\n"
            "   - `cmint edit target <name> --add-define 'win:NOMINMAX' --assets assets --pch '<vector>' --unity-build true --yes --json`\n"
            "   - `cmint build` / `cmint build --target <name>` / `cmint test` / `cmint run` / `cmint ci init --yes --json`\n"
            "4. **Sync manual source edits**: after adding or deleting C++ files (including `.tpp`/`.inl`/`.ipp`) directly, run "
            "`cmint status --sync --yes --json`.\n"},
        {"README.md", "# " + c.at("name").get<std::string>() + "\n\n"
            "C++ project managed by **cmint** (CMake + Ninja + optional vcpkg).\n\n"
            "- **Layout**: `" + layout + "` | **Standard**: `C++" + std::to_string(c.at("standard").get<int>()) +
            "` | **Extensions**: `" + h + "` / `" + s + "` | **Header Guard**: `" + guard_label + "`\n\n"
            R"(## Quick start

Requires CMake 3.28+, Ninja, and a C++ compiler. Run commands from anywhere inside the
project directory (or pass `-C <path>`):

```sh
# 1. Detect and configure this machine's compiler, build type, and optional ccache/sccache.
cmint local
# 2. Configure only when needed and build affected modules incrementally (--target, --all, --fresh).
cmint build
# 3. Build and run an executable target (pass program arguments after --).
cmint run
cmint run -- --help
```

Executables are built under `build/local/bin`. Useful daily commands:

```sh
cmint test                  # Build affected test targets and run enabled CTest cases
cmint status                # Check for untracked/missing files or unlinked dependencies
cmint status --sync         # Register manually added files and prune missing entries
cmint clean                 # Remove build/ and compile_commands.json (--all also cleans vcpkg_installed/)
cmint install               # Build and install artifacts to dist/<project> (or --prefix <dir>)
cmint eject --dry-run       # Preview detaching from cmint into a standalone CMake project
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
# Rename a registered source file (.hxx/.cxx/.tpp/.inl/.ipp) and update CMake and direct #includes.
cmint edit file library)" + s + " --name greeting" + s + R"( --yes
# Preview structural removals before writing changes (supports batch names and --force).
cmint remove class Client --dry-run
cmint remove file old_a)" + h + " old_b" + s + R"( --yes --force
```

For scripted or AI agent use, pass `--yes`, `--dry-run`, `--force` (on `remove`, auto-unlinks
dependent targets/kits, removes dependent tests, and bypasses dangling `#include` checks after
printing diagnostics), and `--json`
(structured success/error JSON). Both `add` and `remove` accept multiple space- or
comma-separated names in one atomic transaction (`target`, `kit`, `class`, `file`, `test`,
plus `deps remove` and `vendor remove`). Options include `--type STATIC|SHARED|INTERFACE|EXECUTABLE`, `--target`, `--kit`,
`--visibility public|internal`, `--template`, `--split-template`, `--template-params`,
`--links`, `--add-link`, `--remove-link`, `--include-prefix`, `--export-macro`,
`--scope`, `--defines`, `--add-define`, `--remove-define`, `--define-scope`,
`--assets`, `--add-asset`, `--remove-asset`, `--pch`, `--unity-build`, `--gui`,
`--exceptions`, `--rtti`, `--compile-options`, `--link-options`, `--system-libs`,
`--warnings-as-errors`, or `add test --framework plain|catch2|gtest`. Macros support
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
- **Safe renames**: rename or remove registered files, classes, kits, and targets via
  `cmint edit` / `cmint remove` so CMake lists, `#include` paths, and `CMINT_*` include
  guards stay synchronized. Class/namespace renames operate on identifier tokens in
  registered sources (skipping comments, literals, and include paths); review `git diff`
  after large refactors.

## Managed tests

```sh
cmint set tests true        # Enable managed CTest targets
cmint add test              # Add a unit test (libraries) or command test (executables)
cmint list test             # List configured tests
cmint edit test <name> --enabled false --timeout 60 --yes
cmint edit test <name> --args '["--check","hello world"]' --yes
cmint edit test <name> --enabled true --yes
cmint test --name <name> --yes
cmint test --select         # Pick one enabled test interactively
cmint remove test <name> --dry-run
```

Libraries default to `--type unit` (a standalone runner executable in `tests/<name>/src`
linked to the tested library). Executables default to `--type command` (runs the built
binary and checks its exit status). Timeout is `1..86400` seconds (default `30`); `--args`
takes a JSON string array (`[]` clears). Unit test runners are never installed.

## Dependencies (vcpkg)

```sh
# Add a vcpkg port, link it to target(s)/kit(s), and install/configure automatically.
cmint deps add fmt
cmint deps add spdlog[fmt] --target <target> --scope PUBLIC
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

Use `--no-install` on `deps add/edit/remove` to update metadata without running CMake/vcpkg
immediately. Use `--package` and `--targets` (plus `--mode CONFIG|MODULE`) for ports without
a built-in CMake mapping, or `--package -` for a manifest-only dependency.

## Local and prebuilt libraries (`vendor`)

Use `cmint vendor` (separate from `cmint deps` for vcpkg) to integrate non-vcpkg external
libraries — prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a` + headers), local header-only
SDKs (`INTERFACE`), or local CMake subdirectories (`CMAKE` via `add_subdirectory`). Works with
or without vcpkg, and stays standalone after `cmint eject`:

```sh
# Guided interactive wizard (default CMake target: vendor::<name>, or <name>::<name> for CMAKE).
cmint vendor add
# Prebuilt Windows DLL + import lib (--copy organizes files into third_party/<name>/ and wires POST_BUILD DLL copy + install).
cmint vendor add foo --type SHARED --include ../foo/include \
  --lib win:../foo/lib/foo.lib --dll win:../foo/bin/foo.dll --copy --target <target> --yes
# Header-only SDK, local CMake subdir, or installed Config.cmake SDK prefix.
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add mysdk --type PREFIX --prefix ../dist/mysdk --package mysdk --cmake-target mysdk::core --copy --yes
# Inspect, interactively edit paths/links/visibility, or remove (--delete-files cleans third_party/<name>/).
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
`cmake/User.cmake`, `.clang-format`, `.clang-tidy`, and `.clangd`.
Machine-local files (`CMakeUserPresets.json`, `compile_commands.json`, `.cmint/local.json`,
`.vscode/`) remain Git-ignored.

To detach from cmint at any time, run `cmint eject --yes` (relocates `.cmint/cmake/` into
`cmake/`, strips generated banners, and removes `.cmint/` so standard `cmake --preset` builds
work standalone).

## Editor and debugging

Open the folder in VS Code, install the recommended extensions, and select the `local`
CMake preset (run `cmint local --yes` if local files were skipped after cloning).
F5 launches `cppvsdbg` on Windows, `CodeLLDB` on macOS, and `GDB` on Linux.
`cmint configure`, `cmint build`, `cmint test`, and VS Code tasks keep root
`compile_commands.json` synchronized for `.clangd` and IntelliSense. If using plain CMake
directly, run `cmint sync` after configuring.
)"}
    };
}

} // namespace cmint::detail
