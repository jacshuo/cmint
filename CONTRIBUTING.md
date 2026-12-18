# Contributing to cmint

Thank you for considering contributing to **cmint**!

## Development Prerequisites

- C++20 compiler (MSVC / Clang / GCC)
- CMake 3.28+ and Ninja
- Bootstrapped [vcpkg](https://github.com/microsoft/vcpkg) checkout with `VCPKG_ROOT` set
- Optional for full E2E checks: `git`, `clang-format`, `clang-tidy`, `python3` (macOS/Linux) or PowerShell 7 (Windows)
- Optional for regenerating `docs/demo.gif`: [VHS](https://github.com/charmbracelet/vhs) and `ffmpeg`

## Build and Run Tests

```sh
# Configure and build (use macos, linux, windows, or windows-arm64 preset from CMakePresets.json)
cmake --preset macos
cmake --build --preset macos --parallel

# Run unit, CLI, and generated-project integration tests
ctest --test-dir build/macos --output-on-failure --no-tests=error

# Run release-script tests and shell installer syntax check
node --test .github/scripts/release.test.cjs
sh -n scripts/install.sh
```

## End-to-End Regression Suite

When adding a feature, CLI option, or bug fix, please update and run the end-to-end test suite:

- **macOS / Linux**:
  ```sh
  ./tests/e2e.sh --cli ./build/macos/cmint
  ```
- **Windows (PowerShell 7)**:
  ```powershell
  pwsh -NoProfile -File .\tests\e2e.ps1 -Cli .\build\windows\cmint.exe
  ```

Both runners automatically discover every public leaf subcommand from `--help` and verify that each one has at least one passing execution scenario.

## Demo GIF

To refresh the terminal walkthrough after CLI changes:

```sh
vhs docs/demo.tape
```

## Release Process

CI runs automatically on every push and pull request targeting `main` across 5 native platforms (`windows-x86_64`, `windows-arm64`, `linux-x86_64`, `linux-arm64`, `macos-arm64`).  
To publish a new GitHub Release, trigger the **CI and Release** workflow manually on `main` via GitHub Actions (`workflow_dispatch`) and select the version bump (`patch`, `minor`, or `major`).
