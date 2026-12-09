Output docs/demo.gif

Set Shell "zsh"
Set FontSize 15
Set Width 1020
Set Height 660
Set Padding 22
Set BorderRadius 10
Set WindowBar Colorful
Set Theme "Catppuccin Mocha"
Set TypingSpeed 80ms
Set Framerate 24

# Quietly prepare a clean workspace with a minimal prompt and a local header-only SDK
Hide
Type 'export PATH="$PWD/build/macos:$PATH"'
Enter
Type "export PROMPT='$ '"
Enter
Type "rm -rf /tmp/cmint-demo && mkdir -p /tmp/cmint-demo && cd /tmp/cmint-demo"
Enter
Type "clear"
Enter
Sleep 500ms
Show
Sleep 800ms

# 1. Scaffold a modern C++23 project (standard CMake + presets + AGENTS.md)
Type "# 1. Create a C++23 project (zero CMake boilerplate)"
Enter
Sleep 600ms
Type "cmint new app --yes --header-guard pragma"
Sleep 700ms
Enter
Sleep 4200ms

# 2. Evolve architecture: add module, runtime assets, PCH, and a local vendor SDK
Hide
Type "cd app && mkdir -p assets third_party/hdrsdk/include && echo 'ok' > assets/cfg.txt && echo '#pragma once' > third_party/hdrsdk/include/sdk.hpp && clear"
Enter
Sleep 300ms
Show
Sleep 500ms
Type "# 2. Add target, runtime assets, PCH, and a local vendor library"
Enter
Sleep 600ms
Type "cmint add target net --type STATIC --yes"
Sleep 600ms
Enter
Sleep 2600ms
Type 'cmint edit target app --links app_core,net --assets assets --pch "<vector>" --yes'
Sleep 700ms
Enter
Sleep 2800ms
Type "cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --target app --yes"
Sleep 700ms
Enter
Sleep 3400ms

# 3. Inspect the live ASCII UML architecture & dependency diagram
Hide
Type "clear"
Enter
Sleep 300ms
Show
Sleep 500ms
Type "# 3. Inspect live UML architecture (targets, vendor libs, assets, PCH)"
Enter
Sleep 600ms
Type "cmint tree"
Sleep 700ms
Enter
Sleep 5500ms

# 4. Build, run, and generate cross-platform GitHub Actions CI
Hide
Type "clear"
Enter
Sleep 300ms
Show
Sleep 500ms
Type "# 4. Build & run + generate GitHub Actions CI"
Enter
Sleep 600ms
Type "cmint run"
Sleep 700ms
Enter
Sleep 4800ms
Type "cmint ci init --platforms ubuntu,macos,windows --yes"
Sleep 700ms
Enter
Sleep 3400ms

# 5. Zero lock-in: one-command detach into standalone CMake anytime
Hide
Type "clear"
Enter
Sleep 300ms
Show
Sleep 500ms
Type "# 5. Zero lock-in: preview detaching into 100% standalone CMake"
Enter
Sleep 600ms
Type "cmint eject --dry-run"
Sleep 700ms
Enter
Sleep 5500ms
