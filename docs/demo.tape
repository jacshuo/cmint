Output docs/demo.gif

Set Shell "zsh"
Set FontSize 15
Set Width 980
Set Height 640
Set Padding 20
Set BorderRadius 10
Set WindowBar Colorful
Set Theme "Catppuccin Mocha"
Set TypingSpeed 55ms
Set Framerate 24

# Quietly prepare a clean workspace with a minimal prompt
Hide
Type 'export PATH="$PWD/build/macos:$PATH"'
Enter
Type "export PROMPT='$ '"
Enter
Type "rm -rf /tmp/cmint-demo && mkdir -p /tmp/cmint-demo && cd /tmp/cmint-demo"
Enter
Type "clear"
Enter
Sleep 400ms
Show
Sleep 500ms

# 1. Scaffold a modern C++23 project (generates standard CMake + AGENTS.md)
Type "cmint new hello --yes --json"
Sleep 600ms
Enter
Sleep 3500ms

# 2. Add a module target
Hide
Type "clear"
Enter
Sleep 200ms
Show
Type "cd hello && cmint add target net --type STATIC --yes --json"
Sleep 600ms
Enter
Sleep 3200ms

# 3. Inspect the ASCII UML architecture diagram
Hide
Type "clear"
Enter
Sleep 200ms
Show
Type "cmint tree"
Sleep 600ms
Enter
Sleep 4200ms

# 4. Configure, build, and run with one command
Type "cmint run"
Sleep 600ms
Enter
Sleep 4800ms

# 5. Zero lock-in: preview one-command detach into standalone CMake
Hide
Type "clear"
Enter
Sleep 200ms
Show
Type "cmint eject --dry-run --json"
Sleep 600ms
Enter
Sleep 4500ms
