# cmint

[![CI and Release](https://github.com/jacshuo/cmint/actions/workflows/ci.yml/badge.svg)](https://github.com/jacshuo/cmint/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/jacshuo/cmint)](https://github.com/jacshuo/cmint/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](./LICENSE)
[![C++](https://img.shields.io/badge/C%2B%2B-17%20%7C%2020%20%7C%2023-00599C.svg)](./README.md)

**English** | [简体中文](./README.zh-CN.md)

**Human-first, Agent-ready C++ project lifecycle CLI** on standard **CMake + Ninja + vcpkg** (C++17 / 20 / 23) for Windows, Linux, and macOS.

> **No new DSL. No custom registry. MIT licensed. 100% ejectable.**  
> Stop hand-editing `CMakeLists.txt`—and stop letting AI coding agents break it. Run `cmint eject --yes` anytime to detach into a clean, standalone modern CMake project.

![cmint demo](./docs/demo.gif)

### 30-Second Quick Start

```sh
# 1. Install (macOS / Linux)
curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
# Windows (PowerShell):
# irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex

# 2. Scaffold a C++23 project, add a vcpkg dependency, inspect UML, and run
cmint new hello --yes
cd hello
cmint deps add fmt --yes
cmint tree
cmint run

# 3. Team onboarding after cloning an existing cmint repo
cmint local --yes && cmint build

# 4. Zero lock-in: detach into plain CMake anytime
cmint eject --yes
cmake --preset local && cmake --build --preset local
```

### How cmint Compares

| Capability | Plain CMake + vcpkg | xmake | cmake-init | **cmint** |
|---|---|---|---|---|
| Standard CMake + vcpkg (no new DSL) | Yes | No (`xmake.lua`) | Yes | **Yes** |
| Ongoing lifecycle management (deps, targets, tests, sync) | Manual | Yes | Scaffold only | **Yes** |
| Smart incremental affected-module build analysis | Manual target selection | Yes | No | **Yes (`cmint build`)** |
| One-command detach to standalone CMake (`eject`) | N/A | No | N/A | **Yes (`cmint eject`)** |
| Human interactive TUI + Agent `--yes --dry-run --json` | No | Partial | No | **Yes + `AGENTS.md`** |
| License | BSD-3 | Apache-2.0 | Unlicense | **MIT** |

### Why cmint?

- **Smart affected-module incremental builds (`cmint build`)**: Tracks project metadata and file fingerprints in `.cmint/local-state.json`, skips redundant CMake configures, reports `Already up to date.` when nothing changed, and builds only affected targets (`-t/--target`, `--all`, `--fresh`).
- **Zero lock-in (`cmint eject`)**: Generates standard `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `Vendors.cmake`, and `Assets.cmake`, preserves `cmake/User.cmake` as a custom extension point, and relocates all managed CMake modules into `cmake/` while removing `.cmint/` in one command.
- **Clear dual dependency model (`deps` vs `vendor`)**:
  - **`cmint deps`** manages **vcpkg registry packages** declaratively (`vcpkg.json` + `find_package`, with `usage` auto-probing and test-only dependency isolation).
  - **`cmint vendor`** manages **non-vcpkg external libraries** — prebuilt binaries (`SHARED`/`STATIC`), header-only SDKs (`INTERFACE`), local CMake subdirectories (`CMAKE`), and **installed `Config.cmake` SDK prefixes (`PREFIX`)**, with automated `POST_BUILD` runtime DLL copy, Unix `BUILD_RPATH`, and `install` rules.
- **Full C++ engineering governance out of the box**:
  - **Runtime assets & build acceleration**: `--assets` / `--add-asset` staging, `--pch`, `--unity-build`, Windows `--gui`, `--exceptions`/`--rtti`, platform/compiler `--compile-options`/`--link-options`, and conditional/scoped `--add-define`/`--define-scope`/`--remove-define`.
  - **Header & template lifecycle**: `.tpp`/`.inl`/`.ipp` split templates, persistent template kits, class template conversion, auto-generated `<prefix>/version.<ext>` & `export.<ext>` headers, and `set header-guard --migrate`.
  - **Team CI & self-maintenance**: cross-platform GitHub Actions generator (`cmint ci init`), Catch2/GTest unit test templates (`add test --framework`), `doctor --check-update`, and hardened in-place `cmint upgrade`.
- **Human-first, Agent-ready**: Every multi-option workflow offers a guided interactive wizard with defaults matching non-interactive `--yes --dry-run --json` execution, explicit partial-edit flags skip prompts for untouched fields, and `cmint new` writes a tailored `AGENTS.md` automatically.

---

## Navigation

### Part 1: By Developer Lifecycle
- [1. Install, Environment Doctor & In-Place Self-Upgrade (`install` / `doctor` / `upgrade`)](#1-install-environment-doctor--in-place-self-upgrade-install--doctor--upgrade)
- [2. Project Creation, Team Onboarding, Local Toolchain & IDE (`new` / `local` / VS Code & `clangd`)](#2-project-creation-team-onboarding-local-toolchain--ide-new--local--vs-code--clangd)
- [3. Daily Incremental Build, Run, Test & Quality Loop (`build` / `run` / `test` / `format` / `lint`)](#3-daily-incremental-build-run-test--quality-loop-build--run--test--format--lint)
- [4. Architecture Evolution, Safe Refactoring & Disk Sync (`target` / `kit` / `class` / `file` / `tree` / `status`)](#4-architecture-evolution-safe-refactoring--disk-sync-target--kit--class--file--tree--status)
- [5. Dual Dependency Governance: `deps` (vcpkg) vs `vendor` (Local / Prebuilt / SDK)](#5-dual-dependency-governance-deps-vcpkg-vs-vendor-local--prebuilt--sdk)
- [6. Shared Settings, Team CI, SDK Packaging & Zero-Lock-In Eject (`set` / `edit` / `ci` / `install` / `eject`)](#6-shared-settings-team-ci-sdk-packaging--zero-lock-in-eject-set--edit--ci--install--eject)

### Part 2: Projects From Simple to Complex
- [Level 1 · Single Executable CLI (`app`)](#level-1--single-executable-cli-app)
- [Level 2 · Multi-Target Workspace (`workspace`, Default)](#level-2--multi-target-workspace-workspace-default)
- [Level 3 · Installable C++ SDK Library (`library`)](#level-3--installable-c-sdk-library-library)
- [Level 4 · Multi-Module Engineering Governance](#level-4--multi-module-engineering-governance)

### Part 3: Reference & Contributing
- [Command Cheat Sheet](#command-cheat-sheet)
- [Developing cmint & Cross-Platform E2E Tests](#developing-cmint--cross-platform-e2e-tests)

---

# Part 1: By Developer Lifecycle

> **Tip**: All project commands work from the project root or **any subdirectory** without passing a path. Pass `-C <path>` to target another directory explicitly.

## 1. Install, Environment Doctor & In-Place Self-Upgrade (`install` / `doctor` / `upgrade`)

### One-Line Install

- **macOS (Apple Silicon) / Linux (x86_64, arm64)**:
  ```sh
  curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
  ```
  *(Optional overrides: `CMINT_VERSION=1.7.0`, `CMINT_INSTALL_DIR=~/.local/bin`)*

- **Windows (PowerShell, x86_64 & arm64)**:
  ```powershell
  irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex
  ```

Both installers verify the archive's SHA-256 checksum against `SHA256SUMS.txt` from [GitHub Releases](https://github.com/jacshuo/cmint/releases/latest) and run a staged `--version` check before replacing an existing binary (with automatic backup restore on Windows failure and `WM_SETTINGCHANGE` PATH broadcast).

### Shell Completion (Optional)

```sh
# bash (~/.bashrc)
eval "$(cmint completion bash)"

# zsh (~/.zshrc)
eval "$(cmint completion zsh)"

# fish (~/.config/fish/config.fish)
cmint completion fish | source

# PowerShell ($PROFILE)
cmint completion powershell | Out-String | Invoke-Expression
```

### Environment Check & Self-Upgrade

**Prerequisites**: CMake 3.28+, Ninja, a C++17/20/23 compiler (MSVC / clang-cl / Clang / GCC), and optionally vcpkg, Git, `clang-format`, `clang-tidy`, and `ccache`/`sccache`.

```sh
cmint doctor                    # Inspect arch, CMake, Ninja, Git, debuggers, launcher, vcpkg & compilers
cmint doctor --check-update     # Also query GitHub Releases for a newer cmint version
cmint upgrade --check           # Check update availability without installing
cmint upgrade                   # Upgrade the currently running cmint binary in-place (SHA-256 verified)
cmint upgrade --version 1.7.0 --force --yes   # Explicit reinstall or downgrade requires --force in non-interactive mode
cmint help deps add             # Equivalent to: cmint deps add --help
```

- `cmint upgrade` defaults to replacing the directory of the currently running executable, warns if `cmint` on `PATH` resolves elsewhere or if `--install-dir` differs, skips no-op reinstalls unless `--force` is passed, guards against accidental downgrades, and downloads the installer strictly from the pinned `v<ver>` tag over HTTPS.
- `cmint doctor` detects compiler families from `--version` output (deduplicating macOS `/usr/bin/g++` Apple Clang shims while keeping Homebrew GCC distinct) and preserves symlink paths for compiler cache launchers (`ccache`/`sccache`).

## 2. Project Creation, Team Onboarding, Local Toolchain & IDE (`new` / `local` / VS Code & `clangd`)

### Creating a Project vs Cloning a Repository

```sh
# Create a new C++23 project interactively or non-interactively (--layout workspace|library|app)
cmint new ./hello
cmint new ./hello --yes --layout workspace --apps cli,daemon --tests --header-guard pragma --git
cmint new ./hello --yes --no-agents   # Skip generating AGENTS.md if unwanted

# Onboarding on a new machine after `git clone`:
cmint local --yes                     # Auto-detects compiler, Ninja, vcpkg, writes .cmint/local.json + CMakeUserPresets.json
```

### Local Toolchain, Build Modes & Compiler Cache (`local`)

Machine-local settings live in `.cmint/local.json`, `.cmint/local-state.json`, and `CMakeUserPresets.json` (Git-ignored). Switching between Windows, macOS, and Linux only requires running `cmint local` once per machine.

```sh
cmint local                                            # Guided setup (compiler, build type, sanitizer, LTO, vcpkg)
cmint local --yes --toolchain 2 --launcher auto        # Use doctor ID 2 and auto-pick ccache or sccache (symlink kept)
cmint local --yes --build-type Release --lto on        # Release mode with compiler-checked LTO
cmint local --yes --vcpkg-root ~/vcpkg
cmint local --yes --triplet arm64-windows-static       # Static vcpkg triplet + aligned static MSVC runtime
cmint local --yes --triplet - --launcher off           # '-' clears overrides
```

### VS Code & `clangd` Integration

`cmint local`, `configure`, `build`, and `test` automatically maintain:
- `CMakeUserPresets.json` (`local` preset for VS Code CMake Tools; presets clearly distinguish sanitizer modes like `macOS | Clang | Debug [ASan + UBSan]`)
- `.vscode/settings.json` & `.vscode/launch.json` (auto-detected debugger for both F5 and CMake Tools debugging with `cppvsdbg`, `CodeLLDB` / `LLDB DAP`, or `GDB`, warning upfront if none is ready)
- Project-root `compile_commands.json` + `.clangd` for accurate completion and diagnostics without manual paths.

### Interactive TUI, Live Progress & Visual `cmint tree` (FTXUI)

When running in an interactive terminal (Windows Terminal, macOS, Linux, VS Code), `cmint` provides an **FTXUI-powered** experience with automatic plain-text fallback for pipes, CI, `--json`, and `CMINT_PLAIN_UI=1`:
- **Guided Wizard & Prompts**: Arrow-key menus, checkbox multi-select, live fuzzy filtering, inline validation errors with actionable `Hint:` / `Did you mean` suggestions, and consequence-aware confirmations (red-bordered warnings for destructive actions like `remove`, `eject`, or `downgrade`).
- **Live Build Progress & Semantic Colors**: Animated spinners for CMake configure and live single-line progress bars for Ninja builds & CTest runs (collapsing cleanly on success, expanding full logs on failure).
- **Interactive `cmint tree` Explorer**: Fullscreen collapsible module & dependency tree with **mouse click/scroll + keyboard** navigation (`↑/↓`/`j/k`, `Enter`/`Space`, `/` live filter, `f` focus closure, `e`/`c` expand/collapse all, `s` save static map), plus a live right-pane **Inspector** showing CMake physical targets/aliases, `Uses`, and `Used By` impact analysis.

## 3. Daily Incremental Build, Run, Test & Quality Loop (`build` / `run` / `test` / `format` / `lint`)

### Smart Incremental Build, Run & Configure

`cmint build` does **not** trigger redundant clean builds: it inspects `.cmint/local-state.json` fingerprints, skips CMake configure when inputs are unchanged, builds only affected non-test targets (or explicitly named targets), and exits cleanly with `Already up to date.` when nothing is dirty.

```sh
cmint build                         # Configure if needed + incrementally build affected non-test targets
cmint build -t core,cli             # Build only specific target(s) and their dependencies
cmint build --all                   # Include affected unit test runners
cmint build --fresh                 # Force cmake --fresh configure + clean rebuild
cmint configure [--fresh]           # Reconfigure and refresh compile_commands.json
cmint sync                          # Copy compile_commands.json from build/local to project root

cmint run                           # Incremental build & run executable (auto-selects single executable)
cmint run server -- --port 8080     # Forward all arguments verbatim after '--'
cmint run --no-build -- --version   # Run existing binary without rebuilding
```

### Managed Tests & Test-Only Dependency Isolation

```sh
cmint set tests true                                                       # Enable managed CTest integration
cmint deps add catch2 --no-install --yes                                   # Add Catch2 (or gtest) first so add test links it automatically
cmint add test rpc-unit --target network --type unit --framework catch2 --yes   # --framework plain|catch2|gtest
cmint add test cli-smoke --target demo --type command --yes
cmint edit test cli-smoke --args '["--version"]' --timeout 15 --yes

cmint test                          # Incrementally build affected test targets & run enabled CTest cases
cmint test --name rpc --yes         # Build & run a single matching test non-interactively
cmint test --select                 # Searchable interactive test picker
cmint test --fresh                  # Force fresh CMake configure before building and running tests
```

- Test-only vcpkg packages (linked only to `test` runners) are wrapped in `if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)` inside `Dependencies.cmake` and **never leak** into installed `PackageConfig.cmake`.
- Build flags (`--defines`, `--pch`, `--compile-options`, etc.) for unit test runner targets can be modified with `cmint edit target <runner_name>`.

### Formatting, Static Analysis & Sanitizers

```sh
cmint format                        # Format all registered business sources with clang-format
cmint format --check                # CI check (non-zero on formatting diffs)
cmint lint                          # Build affected targets and run clang-tidy using compile_commands.json

# Unix runtime sanitizers (validated via CheckCXXSourceCompiles)
cmint local --yes --build-type Debug --sanitizer address --lto off && cmint test
cmint local --yes --sanitizer thread && cmint test
cmint local --yes --sanitizer none
```

## 4. Architecture Evolution, Safe Refactoring & Disk Sync (`target` / `kit` / `class` / `file` / `tree` / `status`)

Every source entity follows a unified three-tier model: **`target`** (library or executable) → **`kit`** (`public` or `internal` module directory) → **`class` / `file`**.

All mutations support `add`, `edit`, `remove`, and `list` across `target`, `kit`, `class`, `file`, and `test`. When explicit edit flags are passed, `cmint` applies them directly without prompting for untouched fields; omitting names enters a searchable/paginated picker (`/filter`, `n`/`p`, `q`). Both `add` and `remove` accept multiple space- or comma-separated names in one atomic transaction.

```sh
# 1. Targets (STATIC, SHARED, INTERFACE, EXECUTABLE; libraries auto-generate <prefix>/version.<ext> & export.<ext>)
cmint add target network --type SHARED --namespace demo::net --yes
cmint add target protocol --type INTERFACE --defines PROTO_V2=1 --yes
cmint edit target network --add-define 'win:NOMINMAX,debug:ENABLE_TRACY=1,PUBLIC:APP_CHANNEL="dev"' --yes
cmint edit target network --define-scope 'debug:ENABLE_TRACY=PUBLIC' --yes
cmint edit target network --remove-define debug:ENABLE_TRACY --yes
cmint edit target network --system-libs win:ws2_32,linux:pthread,framework:Foundation --warnings-as-errors true --yes
cmint edit target network --pch "<vector>,<string>" --unity-build true --exceptions false --rtti false --yes
cmint edit target network --compile-options "clang:-Wno-unused-parameter,msvc:/wd4100" --link-options "unix:-Wl,--as-needed" --yes
cmint edit target app --gui true --assets "assets,configs/app.json:configs/app.json" --yes
cmint edit target app --add-asset "shaders:shaders" --remove-asset "configs/app.json" --yes
cmint edit target app --remove-link core --add-link network --yes
# Pass --namespace alongside --name under --yes to rename target, links, namespace, include/<ns>/, EXPORT/VERSION macros, PCH paths & guards:
cmint edit target core --name engine --namespace engine --yes
# Forced target removal auto-unlinks dependent targets/kits and removes dependent tests:
cmint remove target engine --force --yes

# 2. Kits (public/internal modules) & Classes (split .tpp templates, conversions, token-aware renames)
cmint add kit http --target network --visibility public --yes
cmint add kit cache --target network --template --yes            # Persistent template kit
cmint add class Request --kit http --yes
cmint add class RingBuffer --kit cache --template-params "typename T, std::size_t N" --split-template --yes
cmint edit class Request --name HttpRequest --yes
cmint edit class HttpRequest --template --yes                    # Convert between template and non-template
cmint remove kit legacy --force --yes                            # Auto-clears intra-target kit dependencies

# 3. Files (.hxx/.cxx/.tpp/.inl/.ipp), --force removal & disk drift sync
cmint add file parser.cxx lexer.cxx token.hxx --target network --yes
cmint edit file parser --name token_parser.cxx --yes             # Updates CMake, PCH entries, and direct #includes
cmint remove file token.hxx --force --yes                        # Force remove (detaches .tpp / removes owning class / bypasses #include check)
cmint status                                                     # Report untracked files, missing files, missing local setup, unlinked deps
cmint status --sync                                              # Register IDE-created files (including template kits) & prune deleted ones
```

### Live UML Diagrams (`tree`) & Ownership Boundaries

```sh
cmint tree                          # Full UML component diagram (prompts print/save if exceeding --max-lines)
cmint tree --target network         # Focus on one target and its dependency closure
cmint tree --kit http               # Focus on one kit and its dependency closure
cmint tree --file core_lib.cxx      # Focus on one file, direct #includes, and owning target
cmint tree --target network -o network-depmap.txt
cmint tree --json
```

| Path | Ownership | Notes |
|---|---|---|
| Business sources (`src/`, `include/`, `apps/`, `libraries/`, `tests/`, `third_party/`) | **User-owned** | Edit freely; use `edit`/`remove` or `status --sync` to keep metadata synced |
| `cmake/User.cmake` | **User-owned** | Included at end of root `CMakeLists.txt`; never overwritten |
| `.clang-format`, `.clang-tidy`, `.clangd`, `README.md`, `AGENTS.md` | **User-owned** | Seeded on `new`; `cmint refresh` upgrades unmodified legacy tool configs (`--force` resets) |
| `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `.cmint/cmake/**`, `.cmint/README.md` | **Tool-managed** | Auto-regenerated; manual edits overwrite on next command with a warning |
| `.cmint/project.json`, `.cmint/state.json` | **Commit to Git** | Team metadata database |
| `.cmint/local.json`, `.cmint/local-state.json`, `.cmint/history/`, `CMakeUserPresets.json`, `compile_commands.json`, `build/`, `.serena/` | **Git-ignored** | Machine-local toolchain, incremental cache, undo/redo audit log & MCP state |

## 5. Dual Dependency Governance: `deps` (vcpkg) vs `vendor` (Local / Prebuilt / SDK)

| Dimension | `cmint deps` (vcpkg Registry) | `cmint vendor` (Local / Prebuilt / SDK) |
|---|---|---|
| **Source** | vcpkg ecosystem ports (`fmt`, `spdlog`, `asio`, …) | Prebuilt binaries (`SHARED`/`STATIC`), header-only SDKs (`INTERFACE`), CMake subdirs (`CMAKE`), installed `Config.cmake` prefixes (`PREFIX`) |
| **CMake mechanism** | `vcpkg.json` + `find_package(...)` in `Dependencies.cmake` | `add_library(... IMPORTED GLOBAL)`, `add_subdirectory(...)`, or `find_package(...)` in `Vendors.cmake` |
| **Requires vcpkg?** | Yes (`vcpkg: true`) | **No** (works in zero-vcpkg projects) |
| **Runtime DLL copy & install** | Handled by vcpkg applocal | **Automated** (`POST_BUILD` copy to linked executables/tests + `install(FILES ...)`) |
| **UML label (`cmint tree`)** | `<<vcpkg>>` | `<<vendor>>` |
| **After `cmint eject`** | Standard `cmake/Dependencies.cmake` + `vcpkg.json` | Standard `cmake/Vendors.cmake` + `third_party/` |

### `cmint deps` (vcpkg Packages)

```sh
cmint deps add fmt                                        # Interactive wizard or direct CLI
cmint deps add "spdlog[fmt]" --no-default-features --yes
cmint deps add nlohmann-json --kit http --yes             # Public kits default to PUBLIC; internal kits default to PRIVATE
cmint deps add fmt --no-install --yes                     # Update metadata without invoking CMake/vcpkg yet
cmint deps list [--filter json] [--target app] [--kit http] [--json]
cmint deps edit fmt --add-kit cli --scope PRIVATE --yes
cmint deps remove fmt --yes
```

- Built-in mappings cover 20+ popular ports (`fmt`, `spdlog`, `nlohmann-json`, `cli11`, `catch2`, `gtest`, `benchmark`, `yaml-cpp`, `tomlplusplus`, `asio`, `entt`, `glm`, `glfw3`, `sdl2`, `sdl3`, `imgui`, `sqlite3`, `curl`, `protobuf`, etc.); unknown ports automatically probe `$VCPKG_ROOT/ports/<port>/usage` interactively.
- If config saves cleanly while auto-build fails (e.g. broken C++ code), the dependency remains saved with a warning (and `"installed": false` in `--json`).

### `cmint vendor` (Prebuilt, Header-Only, Local CMake Subdir & Installed SDK Prefix)

```sh
cmint vendor add                                          # Interactive wizard (default target: vendor::<name>, <name>::<name> for CMAKE, <pkg>::core for PREFIX)
cmint vendor add foo --type SHARED --include ../colleague/foo/include \
  --lib win:../colleague/foo/lib/foo.lib --dll win:../colleague/foo/bin/foo.dll \
  --defines FOO_DLL=1 --copy --target app --scope PRIVATE --yes
cmint vendor add math --type STATIC --include third_party/math/include --lib linux:third_party/math/libmath.a --yes
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add math_sdk --type PREFIX --prefix ../dist/math-sdk --package math_sdk --cmake-target math_sdk::core --copy --yes
cmint vendor edit foo --lib win:debug:third_party/foo/lib/food.lib,win:release:third_party/foo/lib/foo.lib --yes
cmint vendor list [--json]
cmint vendor remove foo --delete-files --yes              # Safely removes third_party/<name>/ only if copied by cmint & unshared
```

## 6. Shared Settings, Team CI, SDK Packaging & Zero-Lock-In Eject (`set` / `edit` / `ci` / `install` / `eject`)

```sh
cmint show                         # Print shared project config as JSON
cmint set standard 20              # Change C++ standard (17 | 20 | 23)
cmint set version 1.2.0            # Change project & exported package version
cmint set library-type SHARED      # Switch default linkage (STATIC | SHARED)
cmint set header-guard pragma --migrate --yes   # Switch guard style and migrate all tracked headers
cmint set apps client,server       # Update managed executable list
cmint edit                         # Re-open interactive project wizard
cmint baseline                     # Pin local vcpkg HEAD into vcpkg.json builtin-baseline

# Generate cross-platform GitHub Actions CI workflow (supports interactive wizard or pure CLI)
cmint ci init --platforms ubuntu,macos,windows --format-check --install-check --yes

cmint clean [--all]                # Remove build/ + compile_commands.json (--all also cleans vcpkg_installed/)
cmint refresh [--dry-run] [--force --yes]  # Upgrade managed files and unmodified tool configs to latest defaults
cmint undo --list [--json]         # Visual FTXUI operation timeline & diff inspector (last 10 ops)
cmint undo [--steps N] [--force] [--dry-run] [--json]   # Undo recent operations (--force overwrites local edits)
cmint redo [--steps N] [--force] [--dry-run] [--json]   # Redo previously undone operations
cmint install [--prefix ./sdk-out] # Incremental build & install to dist/<project> or custom prefix (exports Config.cmake)
cmint eject --dry-run              # Preview detaching into standalone CMake (irreversible; no undo)
cmint eject --yes                  # Permanently delete .cmint/ (incl. history) & detach from cmint (cannot undo)
```

---

# Part 2: Projects From Simple to Complex

## Level 1 · Single Executable CLI (`app`)

```sh
cmint new ./wordcount --yes --layout app --git
cd wordcount
cmint deps add fmt --target wordcount --yes
cmint run -- --file README.md
```

## Level 2 · Multi-Target Workspace (`workspace`, Default)

```sh
cmint new ./suite --yes --layout workspace --apps client,server --tests --git
cd suite
cmint add kit protocol --target core --visibility public --yes
cmint add kit mempool --target core --visibility internal --yes
cmint add class Packet --kit protocol --yes
cmint deps add nlohmann-json --kit protocol --scope PUBLIC --yes
cmint run client -- --connect 127.0.0.1:9000
cmint test
```

> **Directory & naming model**: `workspace` puts every target under `libraries/<name>/` or `apps/<name>/` (zero business code at repo root). Logical target names match directory names (`core`, `net`), while physical CMake targets and artifacts are automatically namespaced (`suite_core`, `suite_net`) with aliases `suite::core` / `suite::net` so multiple `cmint` workspaces can be composed via `add_subdirectory` or installed into the same prefix with zero collisions. Public files split `<root>include/<prefix>/[<kit>/]` and `<root>src/[<kit>/]`; internal headers and sources are co-located in `<root>src/internal/[<kit>/]` (executables use `<root>src/[<kit>/]`).

## Level 3 · Installable C++ SDK Library (`library`)

```sh
cmint new ./math-kit --yes --layout library --namespace math_kit --tests
cd math-kit
cmint add kit geometry --target core --visibility public --yes
cmint add class Vector3 --kit geometry --yes
cmint deps add fmt --target core --scope PUBLIC --yes
cmint set library-type SHARED
cmint test
cmint install --prefix ./dist/math-kit-sdk
```

Consume from any external CMake project in 3 lines:
```cmake
find_package(math_kit CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE math_kit::core)
```

## Level 4 · Multi-Module Engineering Governance

```sh
cmint new ./engine --yes --layout workspace --apps editor,headless --tests --git
cd engine
cmint local --yes --launcher auto
cmint add target storage --type STATIC --namespace engine::storage --yes
cmint add target network --type SHARED --namespace engine::net --links storage --scope PRIVATE --yes
cmint add target proto --type INTERFACE --defines ENGINE_PROTO=1 --yes
cmint edit target editor --links core,network,proto --warnings-as-errors true --yes
cmint add kit rpc --target network --visibility public --yes
cmint deps add "spdlog[fmt]" --target storage --scope PRIVATE --yes
cmint deps add nlohmann-json --kit rpc --scope PUBLIC --yes
cmint baseline
cmint deps add catch2 --no-install --yes
cmint add test rpc-tests --target network --type unit --framework catch2 --yes
cmint ci init --platforms ubuntu,macos,windows --format-check --install-check --yes
cmint tree --target editor
cmint format --check && cmint lint && cmint test
```

---

# Command Cheat Sheet

| Category | Command | Purpose |
|---|---|---|
| **Environment** | `cmint doctor [--check-update]` | Inspect compilers, CMake/Ninja/Git, launcher, vcpkg & latest cmint release |
| | `cmint upgrade [--check] [--version] [--install-dir] [--force]` | Check or install a cmint release in-place (pinned tag, SHA-256 + staged check) |
| | `cmint local [dir]` | Configure local toolchain, build type, sanitizer, LTO, `--launcher`, vcpkg |
| **Project** | `cmint new [dir]` | Create a project (`--layout workspace\|library\|app`, `--no-agents`) |
| | `cmint show [dir]` / `edit [dir]` | Inspect JSON settings / edit via wizard |
| | `cmint set <key> <value>` | Update one shared setting (`header-guard --migrate` supported) |
| | `cmint ci init` | Generate GitHub Actions cross-platform CI workflow (wizard or CLI) |
| | `cmint status [--sync]` | Detect & sync disk source drift, missing files, unlinked deps |
| | `cmint refresh [--dry-run] [--force]` | Upgrade managed files & unmodified tool configs (`.clang-tidy`, `.clang-format`, `.clangd`) |
| | `cmint undo [--list] [--steps N] [--force]` | Visual FTXUI audit timeline (or `--list --json`) & rollback of last 10 operations |
| | `cmint redo [--list] [--steps N] [--force]` | Reapply undone operations (supports `add/edit/remove`, `set`, `deps`, `vendor`, `ci init`, `format`) |
| | `cmint eject [--dry-run] [--yes]` | Permanently detach into standalone CMake & delete `.cmint/` (irreversible; no `undo`) |
| **vcpkg Dependencies (`deps`)** | `cmint deps list` | UML ASCII vcpkg dependency graph (`--filter`/`--target`/`--kit`/`--json`) |
| | `cmint deps add [port]` | Add port with target/kit & visibility, auto-install & build |
| | `cmint deps edit [port]` | Interactive or direct dependency link, visibility & mapping editor |
| | `cmint deps remove [port...]` | Remove one or more vcpkg packages and unlink all targets/kits |
| | `cmint baseline [dir]` | Pin local vcpkg HEAD into `vcpkg.json` |
| **Local / Prebuilt (`vendor`)** | `cmint vendor list` | Show vendored libraries (`SHARED`/`STATIC`/`INTERFACE`/`CMAKE`/`PREFIX`) & links |
| | `cmint vendor add [name]` | Add prebuilt binaries, header-only SDK, CMake subdir, or installed `PREFIX` SDK |
| | `cmint vendor edit [name]` | Edit paths, `--cmake-target`, defines, or target/kit links |
| | `cmint vendor remove [name...]` | Remove vendors & links (`--delete-files` cleans unshared `cmint`-copied dirs) |
| **Structure** | `cmint add\|edit\|remove\|list target\|kit\|class\|file\|test` | Manage targets, kits, classes, files & tests (batch `add`/`remove`, `--force` remove) |
| | `cmint tree [--target\|--kit\|--file]` | UML architecture diagram (`--files`, `-o`, `--max-lines`, `--json`) |
| **Build & Run** | `cmint build [-t targets] [--all] [--fresh]` | Smart affected-module incremental configure & build |
| | `cmint run [target] [-- args...]` | Incremental build & run executable with arg/exit-code passthrough |
| | `cmint test [--name] [--select] [--fresh]` | Incrementally build affected test targets & run CTest |
| | `cmint configure [--fresh]` / `sync` | Refresh CMake configuration & sync root `compile_commands.json` |
| | `cmint clean [--all]` / `install [--prefix]` | Clean build cache / build & install SDK artifacts |
| **Quality** | `cmint format [--check]` / `lint` | `clang-format` and `clang-tidy` checks |

---

# Developing cmint & Cross-Platform E2E Tests

See [CONTRIBUTING.md](./CONTRIBUTING.md) for full contributor details.

```sh
# Build and run unit, CLI, and integration tests
cmake --preset macos
cmake --build --preset macos --parallel
ctest --test-dir build/macos --output-on-failure --no-tests=error

# Release script & shell installer verification
node --test .github/scripts/release.test.cjs
sh -n scripts/install.sh

# Run full E2E regression suite (auto-discovers every public leaf command)
./tests/e2e.sh --cli ./build/macos/cmint                               # macOS / Linux
pwsh -NoProfile -File .\tests\e2e.ps1 -Cli .\build\windows\cmint.exe   # Windows
```

## License

[MIT](./LICENSE) © 2026 jacshuo
