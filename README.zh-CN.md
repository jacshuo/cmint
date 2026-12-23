# cmint

[![CI and Release](https://github.com/jacshuo/cmint/actions/workflows/ci.yml/badge.svg)](https://github.com/jacshuo/cmint/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/jacshuo/cmint)](https://github.com/jacshuo/cmint/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](./LICENSE)
[![C++](https://img.shields.io/badge/C%2B%2B-17%20%7C%2020%20%7C%2023-00599C.svg)](./README.zh-CN.md)

[English](./README.md) | **简体中文**

面向现代 C++（C++17 / 20 / 23）的 **Human-first, Agent-ready 工程生命周期 CLI**，基于标准 **CMake + Ninja + vcpkg**，支持 Windows、Linux 和 macOS。

> **不发明新 DSL · 不自建包仓库 · MIT 开源协议 · 一键脱离（100% Ejectable）。**  
> 让人类和 AI 编程助手都不再手改脆弱的 `CMakeLists.txt`——随时执行 `cmint eject --yes`，即可零损脱离为纯标准现代 CMake 工程。

![cmint demo](./docs/demo.gif)

### 30 秒快速上手

```sh
# 1. 一键安装（macOS / Linux）
curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
# Windows（PowerShell）：
# irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex

# 2. 创建 C++23 工程、接入 vcpkg 依赖、查看 UML 架构图并一键编译运行
cmint new hello --yes
cd hello
cmint deps add fmt --yes
cmint tree
cmint run

# 3. 团队成员拉取现有仓库后，两步完成本机环境配置与增量构建
cmint local --yes && cmint build

# 4. 零锁死：随时一键脱离为纯标准 CMake 工程
cmint eject --yes
cmake --preset local && cmake --build --preset local
```

### 与主流方案对比

| 能力 | 纯 CMake + vcpkg | xmake | cmake-init | **cmint** |
|---|---|---|---|---|
| 纯标准 CMake + vcpkg（无新 DSL） | 是 | 否（`xmake.lua`） | 是 | **是** |
| 全生命周期治理（依赖 / 模块 / 测试 / 同步） | 纯手动 | 是 | 仅初始化 | **是** |
| 智能受影响模块分析与增量构建 | 需手工指定目标 | 是 | 否 | **是（`cmint build`）** |
| 一键脱离为独立 CMake 工程（`eject`） | N/A | 否 | N/A | **是（`cmint eject`）** |
| 人类交互向导 + AI Agent `--yes --dry-run --json` | 否 | 部分 | 否 | **是 + 自动生成 `AGENTS.md`** |
| 开源协议 | BSD-3 | Apache-2.0 | Unlicense | **MIT** |

### 核心特性

- **智能受影响模块增量编译（`cmint build`）**：通过 `.cmint/local-state.json` 追踪配置与文件指纹，构建输入未变时自动跳过冗余 Configure，无改动时提示 `Already up to date.`；默认仅增量编译受影响的业务目标，并支持 `-t/--target`、`--all`（含单元测试 runner）与 `--fresh` 强制刷新。
- **零锁死一键脱离（`cmint eject`）**：底层生成标准 `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json`、`Vendors.cmake` 与 `Assets.cmake`，保留 `cmake/User.cmake` 扩展点；随时执行 `cmint eject --yes` 可将全部托管模块迁回 `cmake/` 并删除 `.cmint/`，脱离后依然可直接 `cmake --preset` 编译、运行 `ctest` 并 `cmake --install` 导出 `Config.cmake`。
- **双轨外部依赖清晰分层（`deps` vs `vendor`）**：
  - **`cmint deps`**：专管 **vcpkg 包管理器依赖**（声明式 `vcpkg.json` + `find_package`，自动探测 `usage` 映射，测试专属依赖严格隔离不污染导出包）。
  - **`cmint vendor`**：专管 **非 vcpkg 外部库**（完全不依赖 vcpkg；支持预编译动态/静态库 `SHARED`/`STATIC`、纯头文件 `INTERFACE` SDK、自带 `CMakeLists.txt` 的本地子目录 `CMAKE`，以及**已安装带 `Config.cmake` 的本地 SDK 目录 `PREFIX`**，自动配置 `POST_BUILD` 运行期动态库拷贝、Unix `BUILD_RPATH` 与 `install` 规则）。
- **覆盖日常 C++ 全工程治理痛点**：
  - **运行期资源与目标级编译属性**：`--assets` / `--add-asset` 自动拷贝并打包资源、预编译头（`--pch`）、Unity Build（`--unity-build`）、Windows GUI 子系统（`--gui`）、`--exceptions`/`--rtti`、按平台/编译器的 `--compile-options`/`--link-options`，以及条件/可见性编译宏（`--add-define` / `--define-scope` / `--remove-define`）。
  - **模板与头文件全生命周期**：`.tpp`/`.inl`/`.ipp` 模板实现分离、持久化模板 kit、普通类 ↔ 模板类互转、库级自动生成 `<prefix>/version.<ext>` 与 `export.<ext>` 头文件、`set header-guard --migrate` 批量迁移。
  - **一键团队 CI 与安全自升级**：`cmint ci init` 一键生成跨平台 GitHub Actions 工作流、Catch2/GTest 单元测试模板（`add test --framework`）、`doctor --check-update` 与就地替换的自升级命令 `cmint upgrade`。
- **Human-first, Agent-ready**：所有多选项工作流均提供带默认值的交互向导，且**与纯命令行 `--yes --dry-run --json` 结果严格一致**；显式传入部分编辑参数时自动跳过未修改项提示；配合 ASCII UML 图（`cmint tree`）、`cmint status --sync` 与新建工程自带的 `AGENTS.md`，人类和 AI 助手都能零门槛掌控工程。

---

## 目录导航

### 第一部分：按研发全生命周期顺序
- [1. 安装、环境诊断与安全自升级（`install` / `doctor` / `upgrade`）](#1-安装环境诊断与安全自升级install--doctor--upgrade)
- [2. 创建工程、克隆接手、本机工具链与 IDE 集成（`new` / `local` / VS Code & `clangd`）](#2-创建工程克隆接手本机工具链与-ide-集成new--local--vs-code--clangd)
- [3. 日常增量编译、运行、测试与代码质量闭环（`build` / `run` / `test` / `format` / `lint`）](#3-日常增量编译运行测试与代码质量闭环build--run--test--format--lint)
- [4. 工程结构演进、安全重构与磁盘同步（`target` / `kit` / `class` / `file` / `tree` / `status`）](#4-工程结构演进安全重构与磁盘同步target--kit--class--file--tree--status)
- [5. 双轨外部依赖治理：`deps`（vcpkg）vs `vendor`（本地 / 预编译 / SDK）](#5-双轨外部依赖治理depsvcpkgvs-vendor本地--预编译--sdk)
- [6. 共享配置、团队 CI、SDK 打包与零锁死脱离（`set` / `edit` / `ci` / `install` / `eject`）](#6-共享配置团队-cisdk-打包与零锁死脱离set--edit--ci--install--eject)

### 第二部分：项目从简单到复杂实战用例
- [Level 1 · 极简单程序命令行工具（`app`）](#level-1--极简单程序命令行工具app)
- [Level 2 · 多目标工作区（`workspace`，默认）](#level-2--多目标工作区workspace默认)
- [Level 3 · 可安装分发给外部工程消费的 C++ 库（`library`）](#level-3--可安装分发给外部工程消费的-c-库library)
- [Level 4 · 中大型多模块工程治理](#level-4--中大型多模块工程治理)

### 第三部分：参考与贡献
- [命令速查表](#命令速查表)
- [开发 `cmint` 与运行跨平台端到端回归测试](#开发-cmint-与运行跨平台端到端回归测试)

---

# 第一部分：按研发全生命周期顺序

> **提示**：以下所有操作已有项目的命令，只要你身处项目根目录或**任意子目录**（例如 `src/`、`apps/client/src/`），都无需传目录参数；需要从外部目录操作其他工程时，统一使用 `-C <目录>`。

## 1. 安装、环境诊断与安全自升级（`install` / `doctor` / `upgrade`）

### 一键安装

- **macOS（Apple Silicon）/ Linux（x86_64、arm64）**：
  ```sh
  curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
  ```
  *（可选环境变量：`CMINT_VERSION=1.7.0` 指定版本，`CMINT_INSTALL_DIR=~/.local/bin` 指定安装目录）*

- **Windows（PowerShell，x86_64 / arm64）**：
  ```powershell
  irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex
  ```

安装脚本自动从 [Releases 页面](https://github.com/jacshuo/cmint/releases/latest) 下载压缩包、对照 `SHA256SUMS.txt` 校验 SHA-256，并在替换旧二进制前预检新二进制的 `--version`（Windows 替换失败时自动从备份回滚，并广播 `WM_SETTINGCHANGE` 使 `PATH` 生效）。

### 开启 Shell 自动补全（可选）

```sh
# bash（写入 ~/.bashrc）
eval "$(cmint completion bash)"

# zsh（写入 ~/.zshrc）
eval "$(cmint completion zsh)"

# fish（写入 ~/.config/fish/config.fish）
cmint completion fish | source

# PowerShell（写入 $PROFILE）
cmint completion powershell | Out-String | Invoke-Expression
```

### 环境检查与安全自升级

**前置依赖**：CMake 3.28+、Ninja、C++17/20/23 编译器（MSVC / clang-cl / GCC / Clang），按需配置 vcpkg、Git、`clang-format`、`clang-tidy` 与 `ccache`/`sccache`。

```sh
cmint doctor                    # 检查架构、CMake/Ninja/Git/调试器、launcher、vcpkg 与编译器编号
cmint doctor --check-update     # 检查是否有新版 cmint 发布
cmint upgrade --check           # 仅检查版本更新，不执行安装
cmint upgrade                   # 原地就地升级当前正在运行的 cmint 二进制（SHA-256 校验）
cmint upgrade --version 1.7.0 --force --yes   # 显式重装或降级时非交互模式需传 --force
cmint help deps add             # 等价于 cmint deps add --help
```

- `cmint upgrade` 默认替换当前运行的可执行文件所在目录（若 `--install-dir` 或 `PATH` 解析路径不一致会自动告警），版本相同时跳过重复下载（除非加 `--force`），降级需显式 `--force` 或交互确认，且仅从固定 `v<ver>` tag 下载脚本。
- `cmint doctor` 基于 `--version` 真实输出判断编译器家族（macOS 上自动识别 `/usr/bin/g++` 实为 Apple Clang 并去重，同时保留 Homebrew GCC），对 `ccache`/`sccache` 保留 `PATH` 软链路径，避免随 `brew upgrade` 失效。

## 2. 创建工程、克隆接手、本机工具链与 IDE 集成（`new` / `local` / VS Code & `clangd`）

### 创建新项目 vs 拉取团队项目

```sh
# 创建新项目（支持交互向导或纯命令行；--layout 可选 workspace | library | app）
cmint new ./hello
cmint new ./hello --yes --layout workspace --apps cli,daemon --tests --header-guard pragma --git
cmint new ./hello --yes --no-agents   # 不生成 AGENTS.md

# 换机器或新同事 git clone 已有项目后，一行初始化本机工具链：
cmint local --yes
```

### 本机工具链、构建模式与编译缓存（`local`）

本机配置保存在 `.cmint/local.json`、`.cmint/local-state.json` 与 `CMakeUserPresets.json`（均为 Git 忽略项），跨 Windows / macOS / Linux 协作时各自运行一次 `cmint local` 即可。

```sh
cmint local                                            # 交互选择编译器、构建模式、Sanitizer、LTO、vcpkg 与 triplet
cmint local --yes --toolchain 2 --launcher auto        # 按 doctor 编号选编译器并启用 ccache/sccache
cmint local --yes --build-type Release --lto on        # 切换 Release 并启用检查后的 LTO
cmint local --yes --vcpkg-root ~/vcpkg
cmint local --yes --triplet arm64-windows-static       # Windows 静态 triplet 并自动对齐静态 CRT
cmint local --yes --triplet - --launcher off           # 传 '-' 清除覆盖项
```

### VS Code 与 `clangd` 编辑器集成

`cmint local`、`configure`、`build` 与 `test` 会自动维护：
- `CMakeUserPresets.json`（VS Code CMake Tools 直接选用 `local` 预设，且预设名清晰标注 Sanitizer 状态，例如 `macOS | Clang | Debug [ASan + UBSan]`）
- `.vscode/settings.json` 与 `.vscode/launch.json`（自动检测本地可用调试器并同时配置 F5 与 CMake Tools 调试：`cppvsdbg` / `CodeLLDB` / `LLDB DAP` / `GDB`，未检测到可用调试器时提前告警）
- 项目根目录 `compile_commands.json` + `.clangd`（打开即享精准补全与跳转，无需手配路径）。

### 交互式 TUI、实时进度条与可视化 `cmint tree`（FTXUI）

在交互式终端（Windows Terminal、macOS、Linux、VS Code）下，`cmint` 基于 **FTXUI** 提供现代 CLI 体验，在管道、CI、`--json` 或 `CMINT_PLAIN_UI=1` 下自动无损回退为纯文本模式：
- **向导与人性化提示**：方向键单选、空格多选、实时模糊过滤、输入框正下方内联校验报错与修复建议（`Hint:` / `Did you mean`），以及明确说明操作后果的确认框（`remove`、`eject`、`downgrade` 等高危操作采用红框警示）。
- **实时构建进度与语义配色**：CMake 配置阶段显示动态 Spinner，Ninja 编译与 CTest 执行显示单行实时进度条（成功收拢为单行耗时，失败自动展开完整日志），跨平台自动适配 Unicode/ASCII 与 `NO_COLOR`。
- **交互式 `cmint tree` 依赖浏览器**：全屏可折叠展开树形视图，同时支持**鼠标点击/滚轮与键盘**操作（`↑/↓`/`j/k`、`Enter`/`Space`、`/` 实时搜索过滤、`f` 聚焦依赖闭包、`e`/`c` 全展/全收、`s` 导出文本图），右侧 Inspector 实时展示物理 CMake target/alias、`Uses` 正向依赖与 `Used By` 反向影响面。

## 3. 日常增量编译、运行、测试与代码质量闭环（`build` / `run` / `test` / `format` / `lint`）

### 智能受影响模块增量编译、运行与配置同步

`cmint build` **不会**动辄全量重编：它会检查 `.cmint/local-state.json` 中的配置与源码指纹，输入未变时跳过 CMake Configure，仅增量构建受影响的非测试业务目标；若没有任何变更直接打印 `Already up to date.`。

```sh
cmint build                         # 按需配置并增量构建受影响的业务目标
cmint build -t core,cli             # 仅构建指定目标及其依赖
cmint build --all                   # 连同受影响的单元测试 runner 一并构建
cmint build --fresh                 # 强制执行 cmake --fresh 并全新重建
cmint configure [--fresh]           # 刷新 CMake 配置并更新 compile_commands.json
cmint sync                          # 将 build/local/compile_commands.json 同步到项目根目录

cmint run                           # 增量构建并运行可执行程序（单目标自动运行）
cmint run server -- --port 8080     # 将 '--' 之后的所有参数原样透传给程序（含 --help）
cmint run --no-build -- --version   # 直接运行已编译产物，跳过构建
```

### 托管测试与测试专属依赖隔离

```sh
cmint set tests true                                                       # 开启托管 CTest 测试
cmint deps add catch2 --no-install --yes                                   # 若使用 catch2/gtest 模板，先接入对应依赖即可自动关联
cmint add test rpc-unit --target network --type unit --framework catch2 --yes   # --framework plain|catch2|gtest
cmint add test cli-smoke --target demo --type command --yes
cmint edit test cli-smoke --args '["--version"]' --timeout 15 --yes

cmint test                          # 增量构建受影响的测试目标并运行全部已启用用例
cmint test --name rpc --yes         # 非交互精确运行匹配单个测试
cmint test --select                 # 交互式搜索选择测试运行
cmint test --fresh                  # 强制刷新 CMake 配置后构建测试
```

- 仅被 `test` runner 链接的 vcpkg 包会自动放在 `Dependencies.cmake` 的 `if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)` 内，**永远不会泄漏**到导出库的 `PackageConfig.cmake`。
- 单元测试 runner 的编译期属性（如 `--defines`、`--pch`、`--compile-options`）可通过 `cmint edit target <runner>` 进行编辑。

### 代码格式化、静态分析与 Sanitizer 体检

```sh
cmint format                        # 格式化全部已登记业务源码
cmint format --check                # CI 门禁校验（存在格式差异返回非零）
cmint lint                          # 先编译受影响目标再按真实 compile_commands.json 运行 clang-tidy

# Linux / macOS 运行期 Sanitizer 检查（由 CheckCXXSourceCompiles 自动校验编译器支持）
cmint local --yes --build-type Debug --sanitizer address --lto off && cmint test
cmint local --yes --sanitizer thread && cmint test
cmint local --yes --sanitizer none
```

## 4. 工程结构演进、安全重构与磁盘同步（`target` / `kit` / `class` / `file` / `tree` / `status`）

工程中的全部代码实体遵循统一三层模型：**`target`**（编译单元：库 / 可执行程序 / 测试 runner） → **`kit`**（模块目录，区分 `public` / `internal`） → **`class` / `file`**。

所有结构实体均支持 `add` / `edit` / `remove` / `list` 四大动词；传入显式修改参数时直接完成编辑、**不会**对未涉及字段重复提问；省略实体名称则自动进入可搜索、分页选择器（`/关键词` 搜索、`n`/`p` 翻页、`q` 取消）。`add` 与 `remove` 均支持空格或逗号分隔的多名称单事务批量操作。

```sh
# 1. Target（STATIC / SHARED / INTERFACE / EXECUTABLE；库目标自动生成 <prefix>/version.<ext> 与 export.<ext>）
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
# 使用 --yes 改名 target 时可同时传 --namespace，一键联动命名空间、include/<ns>/、EXPORT/VERSION 宏、PCH 与守卫宏：
cmint edit target core --name engine --namespace engine --yes
# 强制删除 target 会自动解除其他 target/kit 的依赖链接并连带清理关联测试：
cmint remove target engine --force --yes

# 2. Kit（public/internal 模块）与 Class（支持拆分 .tpp 模板、模板转换与词法 Token 级重命名）
cmint add kit http --target network --visibility public --yes
cmint add kit cache --target network --template --yes            # 持久化模板 kit（后续加类默认继承为模板）
cmint add class Request --kit http --yes
cmint add class RingBuffer --kit cache --template-params "typename T, std::size_t N" --split-template --yes
cmint edit class Request --name HttpRequest --yes
cmint edit class HttpRequest --template --yes                    # 普通类 ↔ 模板类互转
cmint remove kit legacy --force --yes                            # 自动解除同 target 下其他 kit 的 depends 依赖

# 3. File（.hxx/.cxx/.tpp/.inl/.ipp）、--force 强删与磁盘漂移同步
cmint add file parser.cxx lexer.cxx token.hxx --target network --yes
cmint edit file parser --name token_parser.cxx --yes             # 自动更新 CMake、PCH 路径与直接 #include
cmint remove file token.hxx --force --yes                        # 绕过残留 #include 检查，并可拆离 .tpp 或联动删除所属 class
cmint status                                                     # 检查磁盘未登记文件、缺失文件、缺失本机配置与未链接依赖
cmint status --sync                                              # 自动登记 IDE 新建文件（模板 kit 中自动设为 headerOnly）并清理缺失项
```

### 架构依赖图（`tree`）与文件所有权边界

```sh
cmint tree                          # 完整 UML 架构与依赖图（超出 --max-lines 时自动提示打印或导出）
cmint tree --target network         # 聚焦单个 target 及其依赖闭包
cmint tree --kit http               # 聚焦单个 kit 及其依赖闭包
cmint tree --file core_lib.cxx      # 聚焦单个文件、直接 #include 与所属 target
cmint tree --target network -o network-depmap.txt
cmint tree --json
```

| 路径 | 所有权 | 说明 |
|---|---|---|
| `src/`、`include/`、`apps/`、`libraries/`、`tests/`、`third_party/` 源码 | **用户所有** | 正常编码；改名/删除建议用 `edit`/`remove` 或用 `status --sync` 对齐 |
| `cmake/User.cmake` | **用户所有** | 顶层 `CMakeLists.txt` 末尾自动引入的自定义扩展点，永不覆盖 |
| `.clang-format`、`.clang-tidy`、`.clangd`、`README.md`、`AGENTS.md` | **用户所有** | 仅首次创建时生成种子；`cmint refresh` 可安全升级未修改的旧版工具配置（`--force` 可强制重置） |
| `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json`、`.cmint/cmake/**`、`.cmint/README.md` | **工具托管** | 命令执行时自动刷新；误手改会在下次命令覆盖并提示 `Warning` |
| `.cmint/project.json`、`.cmint/state.json` | **提交 Git** | 团队共享结构数据库 |
| `.cmint/local.json`、`.cmint/local-state.json`、`.cmint/history/`、`CMakeUserPresets.json`、`compile_commands.json`、`build/`、`.serena/` | **Git 忽略** | 本机工具链配置、增量缓存、undo/redo 审计历史与 MCP 状态 |

## 5. 双轨外部依赖治理：`deps`（vcpkg）vs `vendor`（本地 / 预编译 / SDK）

| 维度 | `cmint deps`（包管理器依赖） | `cmint vendor`（本地 / 预编译 / SDK） |
| :--- | :--- | :--- |
| **来源** | vcpkg 生态包（`fmt`、`spdlog`、`asio` 等） | 预编译库（`SHARED`/`STATIC`）、纯头文件 SDK（`INTERFACE`）、CMake 子目录（`CMAKE`）、已安装 `Config.cmake` SDK（`PREFIX`） |
| **底层 CMake 机制** | `vcpkg.json` + `Dependencies.cmake` 中的 `find_package(...)` | `Vendors.cmake` 中的 `add_library(... IMPORTED GLOBAL)`、`add_subdirectory(...)` 或 `find_package(...)` |
| **是否依赖 vcpkg** | 必须开启 vcpkg（`vcpkg: true`） | **完全不依赖 vcpkg**（零 vcpkg 项目也可直接使用） |
| **运行期 DLL 拷贝与安装** | 由 vcpkg applocal 自动处理 | **自动生成**：`POST_BUILD` 拷到所有依赖它的可执行文件/测试 runner 旁 + `install(FILES ...)` |
| **UML 图标识（`cmint tree`）** | `<<vcpkg>>` | `<<vendor>>` |
| **`cmint eject` 脱离后** | 标准 `cmake/Dependencies.cmake` + `vcpkg.json` | 标准 `cmake/Vendors.cmake` + `third_party/` |

### `cmint deps`（vcpkg 生态包）

```sh
cmint deps add fmt                                        # 交互向导或命令行接入
cmint deps add "spdlog[fmt]" --no-default-features --yes
cmint deps add nlohmann-json --kit http --yes             # 接入 public kit 时默认 PUBLIC，internal kit 默认 PRIVATE
cmint deps add fmt --no-install --yes                     # 仅更新配置，暂不触发 CMake/vcpkg 构建
cmint deps list [--filter json] [--target app] [--kit http] [--json]
cmint deps edit fmt --add-kit cli --scope PRIVATE --yes
cmint deps remove fmt --yes
```

- 内置 20+ 常用库精确映射，其余端口在交互模式自动探测 `$VCPKG_ROOT/ports/<port>/usage` 并给出默认值。
- 若元数据保存成功但自动触发的 CMake/vcpkg 构建失败，配置仍保留生效并输出告警（`--json` 返回 `"installed": false`）。

### `cmint vendor`（本地 / 预编译库与已安装 SDK）

```sh
cmint vendor add                                          # 交互向导（默认目标名 vendor::<name>，CMAKE 为 <name>::<name>，PREFIX 为 <pkg>::core）
cmint vendor add foo --type SHARED --include ../colleague/foo/include \
  --lib win:../colleague/foo/lib/foo.lib --dll win:../colleague/foo/bin/foo.dll \
  --defines FOO_DLL=1 --copy --target app --scope PRIVATE --yes
cmint vendor add math --type STATIC --include third_party/math/include --lib linux:third_party/math/libmath.a --yes
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add math_sdk --type PREFIX --prefix ../dist/math-sdk --package math_sdk --cmake-target math_sdk::core --copy --yes
cmint vendor edit foo --lib win:debug:third_party/foo/lib/food.lib,win:release:third_party/foo/lib/foo.lib --yes
cmint vendor list [--json]
cmint vendor remove foo --delete-files --yes              # 仅安全清理确由 cmint --copy 拷贝且未被其他 vendor 引用的 third_party/<name>/ 目录
```

## 6. 共享配置、团队 CI、SDK 打包与零锁死脱离（`set` / `edit` / `ci` / `install` / `eject`）

```sh
cmint show                         # 输出共享工程配置 JSON
cmint set standard 20              # 修改 C++ 标准（17 | 20 | 23）
cmint set version 1.2.0            # 修改工程及导出包版本号
cmint set library-type SHARED      # 切换默认库链接类型（STATIC | SHARED）
cmint set header-guard pragma --migrate --yes   # 切换头文件守卫风格并批量迁移已有头文件
cmint set apps client,server       # 增删托管可执行目标
cmint edit                         # 重新打开交互式配置向导
cmint baseline                     # 锁定当前本机 vcpkg HEAD 为团队 builtin-baseline

# 一键生成跨平台 GitHub Actions CI 工作流（支持向导或纯命令行）
cmint ci init --platforms ubuntu,macos,windows --format-check --install-check --yes

cmint clean [--all]                # 清理 build/ 与 compile_commands.json（--all 同时清理 vcpkg_installed/）
cmint refresh [--dry-run] [--force --yes]  # 一键升级托管文件与未修改的旧版工具配置（.clang-tidy/.clang-format/.clangd）
cmint undo --list [--json]         # FTXUI 可视化操作时间轴与 diff 审计面板（最近 10 次）
cmint undo [--steps N] [--force] [--dry-run] [--json]   # 撤销最近操作（--force 强制覆盖本地修改）
cmint redo [--steps N] [--force] [--dry-run] [--json]   # 重做已撤销的操作
cmint install [--prefix ./sdk-out] # 增量编译并安装产物与 Config.cmake（默认 dist/<project>）
cmint eject --dry-run              # 预览脱离计划（不可逆操作，不支持 cmint undo）
cmint eject --yes                  # 永久删除 .cmint/（含 undo/redo 历史）并脱离 cmint 托管（无法回退）
```

---

# 第二部分：项目从简单到复杂实战用例

## Level 1 · 极简单程序命令行工具（`app`）

```sh
cmint new ./wordcount --yes --layout app --git
cd wordcount
cmint deps add fmt --target wordcount --yes
cmint run -- --file README.md
```

## Level 2 · 多目标工作区（`workspace`，默认）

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

> **目录与命名模型**：`workspace` 将全部 target 统一放在 `libraries/<name>/` 与 `apps/<name>/` 下（根目录不散落业务源码）。逻辑 target 名与目录名严格一致（`core`、`net`），底层 CMake target 与产物名自动加命名空间前缀（`suite_core`、`suite_net`）并导出别名 `suite::core` / `suite::net`，多 `cmint` 工作区通过 `add_subdirectory` 或安装到同一前缀时零冲突。`public` 拆分 `<root>include/<prefix>/[<kit>/]` 与 `<root>src/[<kit>/]`；`internal` 头文件与源码统一共置在 `<root>src/internal/[<kit>/]`（可执行目标放在 `<root>src/[<kit>/]`）。

## Level 3 · 可安装分发给外部工程消费的 C++ 库（`library`）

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

外部消费工程的 `CMakeLists.txt` 只需 3 行即可链接：
```cmake
find_package(math_kit CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE math_kit::core)
```

## Level 4 · 中大型多模块工程治理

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

# 命令速查表

| 类别 | 命令 | 说明 |
|---|---|---|
| **环境与工具链** | `cmint doctor [--check-update]` | 检查编译器、CMake/Ninja/Git、launcher、vcpkg 及 cmint 最新版本 |
| | `cmint upgrade [--check] [--version] [--install-dir] [--force]` | 原地检查或升级 cmint（固定 tag 下载、SHA-256 与可执行预检） |
| | `cmint local [目录]` | 配置本机工具链、构建模式、Sanitizer、LTO、`--launcher` 与 vcpkg |
| **工程创建与配置** | `cmint new [目录]` | 创建工程（`--layout workspace\|library\|app`，支持 `--no-agents`） |
| | `cmint show [目录]` / `edit [目录]` | 查看配置 JSON / 向导式修改共享配置 |
| | `cmint set <字段> <值>` | 精确修改单个共享配置（`header-guard` 支持 `--migrate`） |
| | `cmint ci init` | 一键生成跨平台 GitHub Actions CI 工作流（向导或纯 CLI） |
| | `cmint status [--sync]` | 检查并同步磁盘新增/缺失文件与配置状态 |
| | `cmint refresh [--dry-run] [--force]` | 一键升级托管文件与未修改的旧版工具配置（`.clang-tidy`/`.clang-format`/`.clangd`） |
| | `cmint undo [--list] [--steps N] [--force]` | FTXUI 可视化审计历史（或 `--list --json`）并撤销最近 10 次操作 |
| | `cmint redo [--list] [--steps N] [--force]` | 重做已撤销的操作（覆盖结构、依赖、`vendor`、`ci init`、`format` 等变更） |
| | `cmint eject [--dry-run] [--yes]` | 永久脱离为独立标准 CMake 并删除 `.cmint/`（不可逆，不支持 `undo`） |
| **vcpkg 包依赖（`deps`）** | `cmint deps list` | ASCII vcpkg 依赖图展示（`--filter`/`--target`/`--kit`/`--json`） |
| | `cmint deps add [端口]` | 关联 target/kit 与 visibility，保存后自动安装构建 |
| | `cmint deps edit [端口]` | 交互式或一行编辑链接、visibility、features 与 CMake 映射 |
| | `cmint deps remove [端口...]` | 批量或单个移除 vcpkg 依赖并清理全部链接 |
| | `cmint baseline [目录]` | 锁定当前 vcpkg HEAD 为团队 `builtin-baseline` |
| **本地/预编译（`vendor`）** | `cmint vendor list` | 展示外部库（`SHARED`/`STATIC`/`INTERFACE`/`CMAKE`/`PREFIX`）与关联图 |
| | `cmint vendor add [名称]` | 接入二进制库、纯头文件 SDK、本地 CMake 子目录或已安装 `PREFIX` SDK |
| | `cmint vendor edit [名称]` | 编辑路径、多平台变体、`--cmake-target`、宏或 target/kit 链接 |
| | `cmint vendor remove [名称...]` | 移除外部库并清理链接（`--delete-files` 仅安全删除未共享的拷贝目录） |
| **结构与测试** | `cmint add\|edit\|remove\|list target\|kit\|class\|file\|test` | 统一管理工程结构、重构改名与托管测试（支持批量、`--force` 强删、`--json`） |
| | `cmint tree [--target\|--kit\|--file]` | 输出 UML 架构关系图（`--files`、`-o`、`--max-lines`、`--json`） |
| **日常构建与运行** | `cmint build [-t 目标] [--all] [--fresh]` | 智能分析受影响模块并增量配置/编译 |
| | `cmint run [目标] [-- 参数...]` | 增量构建并运行可执行目标（透传参数与退出码） |
| | `cmint test [--name] [--select] [--fresh]` | 增量构建受影响测试并运行 CTest |
| | `cmint configure [--fresh]` / `sync` | 刷新 CMake 配置并同步根目录 `compile_commands.json` |
| | `cmint clean [--all]` / `install [--prefix]` | 清理构建缓存 / 增量构建并安装产物与 `Config.cmake` |
| **质量检查** | `cmint format [--check]` / `lint` | `clang-format` 格式检查与 `clang-tidy` 静态分析 |

---

# 开发 `cmint` 与运行跨平台端到端回归测试

完整贡献说明见 [CONTRIBUTING.md](./CONTRIBUTING.md)。

```sh
# 配置、编译与运行 CTest（按平台选用 CMakePresets.json 中的预设：macos / linux / windows / windows-arm64）
cmake --preset macos
cmake --build --preset macos --parallel
ctest --test-dir build/macos --output-on-failure --no-tests=error

# Release 脚本与安装脚本校验
node --test .github/scripts/release.test.cjs
sh -n scripts/install.sh

# 运行全量端到端回归测试（自动覆盖 --help 中全部末级子命令 + 真实 vcpkg 安装编译）
./tests/e2e.sh --cli ./build/macos/cmint                               # macOS / Linux
pwsh -NoProfile -File .\tests\e2e.ps1 -Cli .\build\windows\cmint.exe   # Windows
```

## License

[MIT](./LICENSE) © 2026 jacshuo
