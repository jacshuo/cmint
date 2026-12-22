Output docs/demo.gif

Set Shell "zsh"
Set FontSize 15
Set Width 1200
Set Height 720
Set Padding 20
Set BorderRadius 10
Set WindowBar Colorful
Set Theme "Catppuccin Mocha"
Set TypingSpeed 35ms
Set Framerate 24

# Quietly prepare environment, helper, and external SDK fixture
Hide
Type 'export PATH="$PWD/build/macos:$PATH" VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}" PROMPT="$ "'
Enter
Type 'step() { clear; printf "\033[1;36m==> %s\033[0m\n\n" "$1"; }'
Enter
Type 'rm -rf /tmp/cmint-demo && mkdir -p /tmp/cmint-demo/ext-sdk/include && printf "#pragma once\n" > /tmp/cmint-demo/ext-sdk/include/hdrsdk.hpp && cd /tmp/cmint-demo && clear'
Enter
Sleep 600ms

# Scene 1: Quick Start — Scaffold C++23 workspace & run immediately
Type 'step "1/5  Quick Start — Scaffold C++23 workspace & run immediately"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint new demo --yes --tests --vcpkg --header-guard pragma"
Enter
Sleep 1200ms
Type "cd demo && cmint run"
Enter
Sleep 8500ms

# Scene 2: Workspace / Target / Kit & Co-located Internal Modules
Hide
Type 'step "2/5  Workspace / Target / Kit & Co-located Internal Modules"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint add kit http --target core --visibility public --yes"
Enter
Sleep 1100ms
Type "cmint add kit mempool --target core --visibility internal --yes"
Enter
Sleep 1100ms
Type "cmint add class HttpClient --kit http --yes"
Enter
Sleep 1100ms
Type "cmint deps add fmt --kit http --no-install --yes"
Enter
Sleep 1200ms
Type "cmint vendor add hdrsdk --type INTERFACE --include ../ext-sdk/include --copy --target demo --yes"
Enter
Sleep 2200ms

# Scene 3: Safe Refactoring & Live ASCII UML Architecture
Hide
Type 'step "3/5  Safe Refactoring & Live ASCII UML Architecture"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint edit class HttpClient --name RestClient --yes"
Enter
Sleep 1500ms
Type "cmint tree --yes"
Enter
Sleep 4800ms

# Scene 4: Smart Incremental Build, Tests & Agent-Ready JSON / CI
Hide
Type 'step "4/5  Smart Incremental Build, Tests & Agent-Ready JSON / CI"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint build --all"
Enter
Sleep 7000ms
Type "cmint test"
Enter
Sleep 2800ms
Type "cmint build"
Enter
Sleep 1600ms
Type "cmint ci init --platforms ubuntu,macos,windows --yes --json"
Enter
Sleep 3200ms

# Scene 5: Zero Lock-In — Detach into 100% Standalone CMake Anytime
Hide
Type 'step "5/5  Zero Lock-In — Detach into 100% Standalone CMake Anytime"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint eject --yes"
Enter
Sleep 1800ms
Type "cmake --build --preset local"
Enter
Sleep 8500ms
