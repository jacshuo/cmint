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

# 2. Scaffold, add a vcpkg dependency, inspect the UML graph, and run
cmint new hello --yes
cd hello
cmint deps add fmt --yes
cmint tree
cmint run

# 3. Zero lock-in: detach into plain CMake anytime
cmint eject --yes
cmake --preset local && cmake --build --preset local
```

### How cmint Compares

| Capability | Plain CMake + vcpkg | xmake | cmake-init | **cmint** |
|---|---|---|---|---|
| Standard CMake + vcpkg (no new DSL) | Yes | No (`xmake.lua`) | Yes | **Yes** |
| Ongoing lifecycle management (deps, targets, tests, sync) | Manual | Yes | Scaffold only | **Yes** |
| One-command detach to standalone CMake (`eject`) | N/A | No | N/A | **Yes (`cmint eject`)** |
| Human interactive TUI + Agent `--yes --dry-run --json` | No | Partial | No | **Yes + `AGENTS.md`** |
| License | BSD-3 | Apache-2.0 | Unlicense | **MIT** |

### Why cmint?

- **Zero lock-in (`cmint eject`)**: Generates standard `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `Vendors.cmake`, and `Assets.cmake`, keeps `cmake/User.cmake` as a clean escape hatch, and supports `cmint eject --yes` to relocate all managed CMake modules into `cmake/`, remove `.cmint/`, and leave a 100% standalone CMake project (verified with `ctest` and `cmake --install`).
- **Clear dual dependency model (`deps` vs `vendor`)**:
  - **`cmint deps`** manages **vcpkg registry packages** declaratively (`vcpkg.json` + `find_package`, with `usage` auto-probing and test-only dependency isolation).
  - **`cmint vendor`** manages **local / prebuilt external libraries** without requiring vcpkg — prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a` + headers), header-only SDKs (`INTERFACE`), local CMake subdirs (`CMAKE`), and **installed `Config.cmake` SDK prefixes (`PREFIX`)**, with automatic `POST_BUILD` runtime DLL copy, Unix `BUILD_RPATH`, and `install` rules.
- **99% C++ engineering governance out of the box**:
  - **Runtime assets staging** (`--assets` / `--add-asset`): auto-copy `assets/`, `shaders/`, `configs/` to executable/test output directories and `install` output.
  - **Build acceleration & target flags**: precompiled headers (`--pch`), Unity Build (`--unity-build`), Windows GUI subsystem (`--gui`), `--exceptions`/`--rtti`, platform/compiler `--compile-options`/`--link-options`, and conditional/string compile macros (`win:`, `debug:`, `PUBLIC:`).
  - **Template & header lifecycle**: `.tpp`/`.inl`/`.ipp` split templates, persistent template kits, class template conversion, auto-generated `<prefix>/version.<ext>` headers, and `set header-guard --migrate`.
  - **Team CI & self-maintenance**: one-command GitHub Actions generator (`cmint ci init`), Catch2/GTest unit test templates (`add test --framework`), `doctor --check-update`, and `cmint upgrade`.
- **Human-first, Agent-ready**: Every multi-option workflow offers a guided interactive wizard with defaults, producing the **exact same result** as pure CLI `--yes --dry-run --json` calls; plus ASCII UML diagrams (`cmint tree`), atomic rollback, `cmint status --sync`, and auto-generated `AGENTS.md`.

---

## Navigation

### Part 1: By Usage Frequency (Low → High)
- **Low frequency (setup / machine switch / maintenance)**
  - [1. Install & Environment Check (`doctor`)](#1-install--environment-check-doctor)
  - [2. Local Toolchain, Build Modes & Compiler Cache (`local`)](#2-local-toolchain-build-modes--compiler-cache-local)
  - [3. Shared Settings & Team Dependency Baseline (`set` / `edit` / `baseline`)](#3-shared-settings--team-dependency-baseline-set--edit--baseline)
  - [4. Clean, Install & Eject (`clean` / `install` / `eject`)](#4-clean-install--eject-clean--install--eject)
- **Medium frequency (per feature / module)**
  - [5. Managed vcpkg Package Dependencies (`deps add` / `edit` / `list` / `remove`)](#5-managed-vcpkg-package-dependencies-deps-add--edit--list--remove)
  - [6. Local & Prebuilt External Libraries (`vendor add` / `edit` / `list` / `remove`)](#6-local--prebuilt-external-libraries-vendor-add--edit--list--remove)
  - [7. Architecture Evolution: `target`, `kit`, `class`, `file` & `status --sync`](#7-architecture-evolution-target-kit-class-file--status---sync)
  - [8. UML Dependency Diagrams (`tree`) & Ownership Boundaries](#8-uml-dependency-diagrams-tree--ownership-boundaries)
- **High frequency (daily loop)**
  - [9. Build & Run (`run` / `build` / `configure` / `sync`)](#9-build--run-run--build--configure--sync)
  - [10. Managed Tests & Test-Only Dependency Isolation (`test`)](#10-managed-tests--test-only-dependency-isolation-test)
  - [11. Formatting, Static Analysis & Sanitizers (`format` / `lint` / ASan / TSan)](#11-formatting-static-analysis--sanitizers-format--lint--asan--tsan)

### Part 2: Projects From Simple to Complex
- [Level 1 · Single Executable CLI (`app`)](#level-1--single-executable-cli-app)
- [Level 2 · Core Library + Multiple Executables (`layered`)](#level-2--core-library--multiple-executables-layered)
- [Level 3 · Installable C++ SDK Library (`library`)](#level-3--installable-c-sdk-library-library)
- [Level 4 · Multi-Module Engineering Governance](#level-4--multi-module-engineering-governance)

### Part 3: Reference & Contributing
- [Command Cheat Sheet](#command-cheat-sheet)
- [Developing cmint & Cross-Platform E2E Tests](#developing-cmint--cross-platform-e2e-tests)

---

# Part 1: By Usage Frequency (Low → High)

> **Tip**: All commands operating on an existing project work from the project root or **any subdirectory** without passing a path. To target another directory explicitly, pass `-C <path>`.

## 1. Install & Environment Check (`doctor`)

### One-Line Install (Recommended)

- **macOS (Apple Silicon) / Linux (x86_64, arm64)**:
  ```sh
  curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
  ```
  *(Optional overrides: `CMINT_VERSION=0.1.0`, `CMINT_INSTALL_DIR=~/.local/bin`)*

- **Windows (PowerShell, x86_64 & arm64)**:
  ```powershell
  irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex
  ```

Both installers automatically verify the archive's SHA-256 checksum against `SHA256SUMS.txt` from [GitHub Releases](https://github.com/jacshuo/cmint/releases/latest). You can also download the prebuilt archive manually and add `bin/` to your `PATH`.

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

**Requirements**: CMake 3.28+, Ninja, a C++17/20/23 compiler (MSVC / clang-cl / Clang / GCC), and optionally vcpkg (for third-party dependencies), Git, `clang-format`, `clang-tidy`, and `ccache`/`sccache`.

```sh
# Inspect host arch, CMake, Ninja, Git, debuggers, compiler cache launcher, vcpkg, and compilers
cmint doctor

cmint --help
cmint --version
cmint help deps add
```

## 2. Local Toolchain, Build Modes & Compiler Cache (`local`)

Machine-local settings live in `.cmint/local.json` and `CMakeUserPresets.json` (Git-ignored). Switching between Windows, macOS, and Linux only requires running `cmint local --yes` once per machine.

```sh
# Interactive local setup (compiler, build type, sanitizer, LTO, vcpkg root & triplet)
cmint local

# Auto-detect recommended toolchain and preserve existing local overrides
cmint local --yes

# Switch compiler by doctor ID and enable compiler cache (auto picks ccache or sccache)
cmint local --yes --toolchain 2 --launcher auto

# Switch to Release + checked LTO
cmint local --yes --build-type Release --lto on

# Configure vcpkg root and optional triplet (Windows *-static automatically aligns static CRT)
cmint local --yes --vcpkg-root ~/vcpkg
cmint local --yes --triplet arm64-windows-static
```

> Presets generated for VS Code CMake Tools clearly distinguish sanitizer states (e.g., `macOS | Clang | Debug [No Sanitizer]` vs `macOS | Clang | Debug [ASan + UBSan]` and `Local | macOS Clang (arm64) | Debug [No Sanitizer]`).

## 3. Shared Settings & Team Dependency Baseline (`set` / `edit` / `baseline`)

```sh
cmint show                       # Print shared project config as JSON
cmint set standard 20            # Update one shared setting without passing a path
cmint set version 1.2.0
cmint set library-type SHARED    # STATIC or SHARED
cmint set header-guard pragma    # guard (#ifndef/#define, default) or pragma (#pragma once); add --migrate to convert existing headers
cmint set apps client,server
cmint set tests true
cmint edit                       # Re-open interactive project wizard
cmint baseline                   # Pin local vcpkg HEAD into vcpkg.json builtin-baseline
```

## 4. Clean, Install & Eject (`clean` / `install` / `eject`)

```sh
cmint clean --dry-run            # Preview cleanup
cmint clean                      # Remove build/ and compile_commands.json (keeps vcpkg_installed/)
cmint clean --all                # Also remove vcpkg_installed/

cmint install                    # Incremental build & install to dist/<project>
cmint install --prefix ./sdk-out # Install libraries, headers, binaries, and Config.cmake

cmint eject --dry-run            # Preview detaching from cmint (relocates .cmint/cmake/ -> cmake/)
cmint eject --yes                # Detach into a 100% standalone CMake project and remove .cmint/
```

## 5. Managed vcpkg Package Dependencies (`deps add` / `edit` / `list` / `remove`)

> **Scope of `deps`**: Use `cmint deps` exclusively for **vcpkg registry packages** (declarative `vcpkg.json` + CMake `find_package`, resolved and built by vcpkg per platform/triplet). For colleague-delivered binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a`), local header-only SDKs, or local CMake subdirectories, use [`cmint vendor`](#6-local--prebuilt-external-libraries-vendor-add--edit--list--remove) instead.

```sh
# Interactive add: choose target(s)/kit(s) and PRIVATE/PUBLIC visibility, then auto-install & build
cmint deps add fmt

# Features & non-interactive flags
cmint deps add "spdlog[fmt]" --no-default-features --yes
cmint deps add nlohmann-json --kit http --scope PUBLIC --yes
cmint deps add fmt --no-install --yes   # Update config without triggering CMake/vcpkg yet

# View UML ASCII dependency diagrams (supports --filter, --target, --kit, --json)
cmint deps list
cmint deps list --kit http --json

# Interactive UML dependency editor (add/remove target or kit links, change visibility, edit mapping, or remove)
cmint deps edit
cmint deps edit fmt --add-kit cli --scope PRIVATE --yes

# Remove dependency and clean up all target/kit links
cmint deps remove
cmint deps remove fmt --yes
```

> Built-in CMake mappings cover 20+ popular ports (`fmt`, `spdlog`, `nlohmann-json`, `cli11`, `catch2`, `gtest`, `benchmark`, `yaml-cpp`, `tomlplusplus`, `asio`, `entt`, `glm`, `glfw3`, `sdl2`, `sdl3`, `imgui`, `sqlite3`, `curl`, `protobuf`, etc.). For any other port, interactive mode automatically probes `$VCPKG_ROOT/ports/<port>/usage` for `find_package` and target hints.

## 6. Local & Prebuilt External Libraries (`vendor add` / `edit` / `list` / `remove`)

> **Scope of `vendor`**: Use `cmint vendor` for **non-vcpkg external libraries** — prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a` + headers), local header-only libraries, or local CMake subdirectories (`add_subdirectory`). It does **not** require vcpkg, generates `.cmint/cmake/Vendors.cmake`, and cleanly relocates to `cmake/Vendors.cmake` on `cmint eject`.

### `deps` vs `vendor` Semantic Boundary

| Dimension | `cmint deps` (Package Manager) | `cmint vendor` (Local / Prebuilt) |
|---|---|---|
| **Source** | vcpkg ecosystem ports (`fmt`, `spdlog`, `asio`, …) | Prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a`), local header-only SDKs, or local CMake subdirs |
| **CMake mechanism** | `vcpkg.json` + `find_package(...)` in `Dependencies.cmake` | `add_library(... IMPORTED GLOBAL)` or `add_subdirectory(...)` in `Vendors.cmake` |
| **Requires vcpkg?** | Yes (`vcpkg: true`) | **No** (works in zero-vcpkg projects) |
| **Runtime DLL copy & install** | Handled by vcpkg applocal | **Automated** (`POST_BUILD` copy to linked executables/tests + `install(FILES ...)`) |
| **UML label (`cmint tree`)** | `<<vcpkg>>` | `<<vendor>>` |
| **After `cmint eject`** | Standard `cmake/Dependencies.cmake` + `vcpkg.json` | Standard `cmake/Vendors.cmake` + `third_party/` |

### Supported Vendor Types & Usage

Every multi-option `vendor` command provides an interactive wizard with defaults (identical result to pure CLI `--yes --json`):

```sh
# 1. Interactive wizard (guides type, CMake target [default: vendor::<name>], paths, --copy, and target/kit links)
cmint vendor add

# 2. SHARED prebuilt library (e.g. colleague-delivered Windows DLL + import lib; --copy organizes into third_party/foo/)
cmint vendor add foo \
  --type SHARED \
  --include ../colleague/foo/include \
  --lib win:../colleague/foo/lib/foo.lib \
  --dll win:../colleague/foo/bin/foo.dll \
  --defines FOO_DLL=1 \
  --copy \
  --target app \
  --scope PRIVATE \
  --yes

# 3. Platform & Debug/Release variants (win:/macos:/linux:/unix:, debug:/release:/relwithdebinfo:/minsizerel:)
cmint vendor edit foo \
  --lib win:debug:third_party/foo/lib/food.lib,win:release:third_party/foo/lib/foo.lib,macos:third_party/foo/lib/libfoo.dylib \
  --dll win:debug:third_party/foo/bin/food.dll,win:release:third_party/foo/bin/foo.dll \
  --yes

# 4. STATIC prebuilt library, INTERFACE header-only SDK, CMAKE local subdir, or PREFIX installed Config.cmake SDK
cmint vendor add math --type STATIC --include third_party/math/include --lib linux:third_party/math/libmath.a --yes
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add math_sdk --type PREFIX --prefix ../dist/math-sdk --package math_sdk --cmake-target math_sdk::core --copy --yes

# 5. Inspect dependency graph, interactively edit links/paths/target-name, or remove (--delete-files removes third_party/<name>/)
cmint vendor list
cmint vendor edit foo
cmint vendor remove foo --delete-files --yes
```

## 7. Architecture Evolution: `target`, `kit`, `class`, `file` & `status --sync`

```sh
# Targets: STATIC, SHARED, INTERFACE (header-only), or EXECUTABLE (every library generates <prefix>/version.<ext>)
cmint add target network --type SHARED --namespace demo::net --yes
cmint add target protocol --type INTERFACE --defines PROTO_V2=1 --yes
cmint edit target network --add-define 'win:NOMINMAX,debug:ENABLE_TRACY=1,PUBLIC:APP_CHANNEL="dev"' --yes
cmint edit target network --define-scope 'debug:ENABLE_TRACY=PUBLIC' --yes
cmint edit target network --remove-define debug:ENABLE_TRACY --yes
cmint edit target network                                    # Interactive mode includes optional macro manager
cmint edit target network --system-libs win:ws2_32,linux:pthread,framework:Foundation --warnings-as-errors true --yes
# Build acceleration (PCH + Unity Build), runtime assets staging/install, GUI subsystem & compiler/linker flags
cmint edit target network --pch "<vector>,<string>" --unity-build true --exceptions false --rtti false --yes
cmint edit target network --compile-options "clang:-Wno-unused-parameter,msvc:/wd4100" --link-options "unix:-Wl,--as-needed" --yes
cmint edit target app --gui true --assets "assets,configs/app.json:configs/app.json" --yes
cmint edit target app --add-asset "shaders:shaders" --remove-asset "configs/app.json" --yes
cmint edit target app --remove-link demo_core --add-link network --yes
cmint edit target demo_core --name engine --namespace engine --yes   # Renames target, links, namespace, include/<ns>/, EXPORT/VERSION macros & include guards
cmint remove target engine --force --yes                             # Force remove target and auto-unlink dependent targets/kits/tests

# Kits (public/internal modules inside a target) & Classes (including split .tpp templates & conversions)
cmint add kit http --target network --visibility public --yes
cmint add kit cache --target network --template --yes        # Persistent template kit (classes default to templates)
cmint add class Request --kit http --yes
cmint add class RingBuffer --kit cache --template-params "typename T, std::size_t N" --split-template --yes
cmint edit class Request --name HttpRequest --yes            # Renames files, include guards, symbol & references
cmint edit class HttpRequest --template --yes                # Convert class between template and non-template

# Files (.hxx/.cxx/.tpp/.inl/.ipp), batch add/remove, --force removal & IDE drift sync
cmint add file parser.cxx lexer.cxx token.hxx --target network --yes  # Batch add (space- or comma-separated)
cmint add file detail.inl --target protocol --yes
cmint edit file parser --name token_parser.cxx --yes         # Rewrites direct #includes automatically
cmint remove file token_parser.cxx lexer.cxx --yes           # Batch remove (atomic; lists referencing file:line if blocked)
cmint remove file token.hxx --force --yes                    # Force remove even when other sources still #include it
cmint status                                                 # Detect untracked/missing files & unlinked deps
cmint status --sync                                          # Register IDE-created files & prune deleted ones
```

## 8. UML Dependency Diagrams (`tree`) & Ownership Boundaries

```sh
# Full UML component diagram (prompts 1=print / 2=dump to <name>-depmap.txt when output exceeds 40 lines)
cmint tree

# Focus on one target, kit, or file (with direct #include arrows)
cmint tree --target network
cmint tree --kit http
cmint tree --file library.cxx
cmint tree --target network -o network-depmap.txt
```

- **User-owned**: All business sources (`src/`, `include/`, `apps/`, `libraries/`, `tests/`, `third_party/`), `cmake/User.cmake`, `.clang-format`, `.clang-tidy`, `.clangd`, `README.md`.
- **Tool-managed**: `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `.cmint/cmake/**` (commit `.cmint/project.json` and `.cmint/state.json` to Git).

## 9. Build & Run (`run` / `build` / `configure` / `sync`)

```sh
# Incremental build & run (auto-selects the single executable; forwards args after '--' verbatim)
cmint run
cmint run server -- --port 8080 --help
cmint run --no-build -- --version

# Full configure + build / configure + sync compile_commands.json for clangd
cmint build
cmint configure
cmint sync
```

## 10. Managed Tests & Test-Only Dependency Isolation (`test`)

```sh
cmint test                              # Build & run all enabled tests
cmint test --name rpc                   # Run a single test (fuzzy match)
cmint test --select                     # Interactive searchable picker

cmint add test rpc-unit --target network --type unit --framework catch2 --yes   # --framework plain|catch2|gtest
cmint add test cli-smoke --target demo --type command --yes
cmint edit test cli-smoke --args '["--version"]' --timeout 15 --yes

# One-command GitHub Actions CI workflow (interactive wizard or pure CLI)
cmint ci init --platforms ubuntu,macos,windows --format-check --install-check --yes

# Self-check & self-upgrade
cmint doctor --check-update
cmint upgrade --check
cmint upgrade

# Test-only dependencies never leak into installed library PackageConfig.cmake
cmint deps add catch2 --package Catch2 --targets Catch2::Catch2WithMain --target rpc-unit --yes
```

## 11. Formatting, Static Analysis & Sanitizers (`format` / `lint` / ASan / TSan)

```sh
cmint format                            # Format all registered business sources
cmint format --check                    # CI check (non-zero on diff)
cmint lint                              # Build & run clang-tidy using compile_commands.json

# Unix ASan+UBSan / TSan checks
cmint local --yes --build-type Debug --sanitizer address --lto off
cmint test
cmint local --yes --sanitizer thread
cmint test
cmint local --yes --sanitizer none
```

---

# Part 2: Projects From Simple to Complex

## Level 1 · Single Executable CLI (`app`)

```sh
cmint new ./wordcount --yes --layout app --git
cd wordcount
cmint deps add fmt                      # Pick target:wordcount -> auto-installs & builds
cmint run -- --file README.md
```

## Level 2 · Core Library + Multiple Executables (`layered`)

```sh
cmint new ./suite --yes --layout layered --apps client,server --tests --git
cd suite
cmint add kit protocol --target suite_core --visibility public --yes
cmint add class Packet --kit protocol --yes
cmint deps add nlohmann-json --kit protocol --scope PUBLIC --yes
cmint run client -- --connect 127.0.0.1:9000
cmint test
```

## Level 3 · Installable C++ SDK Library (`library`)

```sh
cmint new ./math-kit --yes --layout library --namespace math_kit --tests
cd math-kit
cmint add kit geometry --target math_kit_core --visibility public --yes
cmint add class Vector3 --kit geometry --yes
cmint deps add fmt --target math_kit_core --scope PUBLIC --yes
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
cmint new ./engine --yes --layout layered --apps editor,headless --tests --git
cd engine
cmint local --yes --launcher auto
cmint add target storage --type STATIC --namespace engine::storage --yes
cmint add target network --type SHARED --namespace engine::net --links storage --scope PRIVATE --yes
cmint add target proto --type INTERFACE --defines ENGINE_PROTO=1 --yes
cmint edit target editor --links engine_core,network,proto --warnings-as-errors true --yes
cmint add kit rpc --target network --visibility public --yes
cmint deps add "spdlog[fmt]" --target storage --scope PRIVATE --yes
cmint deps add nlohmann-json --kit rpc --scope PUBLIC --yes
cmint baseline
cmint add test rpc-tests --target network --type unit --yes
cmint deps add catch2 --package Catch2 --targets Catch2::Catch2WithMain --target rpc-tests --yes
cmint tree --target editor
cmint format --check && cmint lint && cmint test
```

---

# Command Cheat Sheet

| Category | Command | Purpose |
|---|---|---|
| **Environment** | `cmint doctor [--check-update]` | Inspect compilers, CMake/Ninja/Git, launcher, vcpkg & latest cmint release |
| | `cmint upgrade [--check] [--version]` | Check for or install a newer cmint release (SHA-256 verified) |
| | `cmint local [dir]` | Configure local toolchain, build type, sanitizer, LTO, `--launcher` |
| **Project** | `cmint new [dir]` | Create a project (`--layout app\|layered\|library`) |
| | `cmint show [dir]` / `edit [dir]` | Inspect JSON settings / edit via wizard |
| | `cmint set <key> <value>` | Update one shared setting (`header-guard --migrate` supported) |
| | `cmint ci init` | Generate GitHub Actions cross-platform CI workflow (wizard or CLI) |
| | `cmint status [--sync]` | Detect & sync disk source drift, missing files, unlinked deps |
| | `cmint eject [--dry-run] [--yes]` | Detach into a 100% standalone CMake project and remove `.cmint/` |
| **vcpkg Dependencies (`deps`)** | `cmint deps list` | UML ASCII vcpkg dependency graph (`--filter`/`--target`/`--kit`/`--json`) |
| | `cmint deps add [port]` | Interactive add with target/kit & visibility, auto-install & build |
| | `cmint deps edit [port]` | Interactive UML dependency editor |
| | `cmint deps remove [port...]` | Remove one or more vcpkg packages and unlink all targets/kits |
| | `cmint baseline [dir]` | Pin local vcpkg HEAD into `vcpkg.json` |
| **Local / Prebuilt (`vendor`)** | `cmint vendor list` | Show vendored libraries (`SHARED`/`STATIC`/`INTERFACE`/`CMAKE`/`PREFIX`) & links |
| | `cmint vendor add [name]` | Interactive/CLI add for DLL/lib/so/dylib, header-only SDK, or local CMake subdir |
| | `cmint vendor edit [name]` | Interactive/CLI edit for paths, `--cmake-target`, defines, or target/kit links |
| | `cmint vendor remove [name...]` | Remove one or more vendors and unlink all targets/kits (`--delete-files` cleans `third_party/`) |
| **Structure** | `cmint add\|edit\|remove\|list target\|kit\|class\|file\|test` | Manage targets, kits, classes, files, and tests (batch `add`/`remove`, `--force` remove) |
| | `cmint tree [--target\|--kit\|--file]` | UML architecture diagram with overflow dump prompt |
| **Build & Run** | `cmint run [target] [-- args...]` | Incremental build & run executable with arg/exit-code passthrough |
| | `cmint build` / `test` / `configure` / `sync` | Configure, build, test, and sync `compile_commands.json` |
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

# Run full E2E regression suite (auto-discovers every public leaf command)
./tests/e2e.sh --cli ./build/macos/cmint                        # macOS / Linux
pwsh -NoProfile -File .\tests\e2e.ps1 -Cli .\build\windows\cmint.exe  # Windows
```

## License

[MIT](./LICENSE) © 2026 jacshuo
