Output docs/demo.gif

Set Shell "zsh"
Set FontSize 14
Set Width 1240
Set Height 760
Set Padding 18
Set BorderRadius 10
Set WindowBar Colorful
Set Theme "Catppuccin Mocha"
Set TypingSpeed 32ms
Set Framerate 24

# Quietly prepare environment, helper, external SDK fixture, and mock large workspace 'nebula'
Hide
Type 'export PATH="$PWD/build/macos:$PATH" VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}" PROMPT="$ "'
Enter
Type 'step() { clear; printf "\033[1;36m==> %s\033[0m\n\n" "$1"; }'
Enter
Type 'rm -rf /tmp/cmint-demo && mkdir -p /tmp/cmint-demo/ext-sdk/include && printf "#pragma once\n" > /tmp/cmint-demo/ext-sdk/include/hdrsdk.hpp'
Enter
# Mock realistic large C++23 workspace 'nebula' for the interactive cmint tree showcase
Type 'cd /tmp/cmint-demo && cmint new nebula --yes --apps editor,server --tests --vcpkg --header-guard pragma --no-local >/dev/null 2>&1 && cd nebula'
Enter
Type 'cmint add target net --type SHARED --links core --yes >/dev/null 2>&1 && cmint add target render --type SHARED --links core --yes >/dev/null 2>&1 && cmint add target physics --type STATIC --links core --yes >/dev/null 2>&1'
Enter
Type 'cmint edit target editor --add-link net,render,physics --yes >/dev/null 2>&1 && cmint edit target server --add-link net,physics --yes >/dev/null 2>&1'
Enter
Type 'cmint add kit http --target net --visibility public --yes >/dev/null 2>&1 && cmint add kit rpc --target net --visibility public --yes >/dev/null 2>&1 && cmint add kit mempool --target core --visibility internal --yes >/dev/null 2>&1 && cmint add kit math --target core --visibility public --template --yes >/dev/null 2>&1'
Enter
Type 'cmint add kit vulkan --target render --visibility public --yes >/dev/null 2>&1 && cmint add kit shaders --target render --visibility internal --yes >/dev/null 2>&1 && cmint add kit rigid --target physics --visibility public --yes >/dev/null 2>&1'
Enter
Type 'cmint add class HttpClient --kit http --yes >/dev/null 2>&1 && cmint add class RpcRouter --kit rpc --yes >/dev/null 2>&1 && cmint add class ArenaPool --kit mempool --yes >/dev/null 2>&1 && cmint add class Vec3 --kit math --template --yes >/dev/null 2>&1 && cmint add class SwapChain --kit vulkan --yes >/dev/null 2>&1 && cmint add class RigidBody --kit rigid --yes >/dev/null 2>&1'
Enter
Type 'cmint deps add fmt --kit http --no-install --yes >/dev/null 2>&1 && cmint deps add spdlog --target core --no-install --yes >/dev/null 2>&1 && cmint vendor add hdrsdk --type INTERFACE --include ../ext-sdk/include --copy --target render --yes >/dev/null 2>&1'
Enter
Type 'cd /tmp/cmint-demo && clear'
Enter
Sleep 800ms

# Scene 1: Quick Start — Interactive FTXUI Wizard & Live Build Progress
Type 'step "1/4  Quick Start — FTXUI Interactive Wizard & Live Build Progress"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint new demo --tests --vcpkg --header-guard pragma"
Enter
Sleep 1000ms
# Select Quick start
Up
Sleep 450ms
Enter
Sleep 800ms
# Accept project name [demo]
Enter
Sleep 800ms
# Accept executable name [demo]
Enter
Sleep 1000ms
# Confirm Review project card [Yes]
Enter
Sleep 1200ms
Type "cd demo && cmint run"
Enter
Sleep 8000ms

# Scene 2: Modular Workspace — Target / Kit (co-located internal) / Dual Deps
Hide
Type 'step "2/4  Modular Workspace — Public & co-located internal kits + deps"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint add kit http --target core --visibility public --yes"
Enter
Sleep 900ms
Type "cmint add kit mempool --target core --visibility internal --yes"
Enter
Sleep 900ms
Type "cmint add class HttpClient --kit http --yes"
Enter
Sleep 900ms
Type "cmint deps add fmt --kit http --no-install --yes"
Enter
Sleep 900ms
Type "cmint edit class HttpClient --name RestClient --yes"
Enter
Sleep 1200ms
Type "cmint build --all"
Enter
Sleep 6500ms
Type "cmint test"
Enter
Sleep 2600ms

# Scene 3: Highlight — Interactive FTXUI cmint tree on large 'nebula' engine
Hide
Type 'cd /tmp/cmint-demo/nebula && step "3/4  Interactive cmint tree — Collapsible Explorer & Live Inspector (nebula)"'
Enter
Sleep 200ms
Show
Sleep 300ms
Type "cmint tree"
Enter
Sleep 1500ms
Down
Sleep 500ms
Down
Sleep 500ms
Down
Sleep 700ms
Down
Sleep 600ms
# Expand 'net' kit children and inspect HttpClient / Uses / Used By
Down
Sleep 600ms
Enter
Sleep 900ms
Down
Sleep 900ms
# Expand all to show rich structure
Type "e"
Sleep 1400ms
Down
Sleep 600ms
Down
Sleep 600ms
# Live fuzzy search
Type "/"
Sleep 350ms
Type "http"
Sleep 1500ms
Escape
Sleep 600ms
# Focus dependency closure on a target
Down
Sleep 500ms
Down
Sleep 500ms
Type "f"
Sleep 1500ms
Type "q"
Sleep 500ms
Type "q"
Sleep 400ms

# Scene 4: Zero Lock-In — Detach into 100% Standalone CMake
Hide
Type 'cd /tmp/cmint-demo/demo && step "4/4  Zero Lock-In — Detach into 100% Standalone CMake Anytime"'
Enter
Sleep 150ms
Show
Sleep 400ms
Type "cmint eject --yes"
Enter
Sleep 1600ms
Type "cmake --build --preset local"
Enter
Sleep 4500ms
