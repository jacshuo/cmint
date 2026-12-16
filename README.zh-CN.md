# cmint

[![CI and Release](https://github.com/jacshuo/cmint/actions/workflows/ci.yml/badge.svg)](https://github.com/jacshuo/cmint/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/jacshuo/cmint)](https://github.com/jacshuo/cmint/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](./LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-17%20%7C%2020%20%7C%2023-00599C.svg)](./README.zh-CN.md)

[English](./README.md) | **简体中文**

面向现代 C++（C++17 / 20 / 23）的 **Human-first, Agent-ready 工程生命周期 CLI**，基于标准 **CMake + Ninja + vcpkg**，支持 Windows、Linux 和 macOS。

> **不发明新 DSL · 不自建包仓库 · MIT 商用友好 · 一键脱离（100% Ejectable）。**  
> 让人类和 AI 编程助手都不再手改脆弱的 `CMakeLists.txt`——随时执行 `cmint eject --yes`，即可零损脱离为纯标准现代 CMake 工程。

![cmint demo](./docs/demo.gif)

### 30 秒快速上手

```sh
# 1. 一键安装（macOS / Linux）
curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
# Windows（PowerShell）：
# irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex

# 2. 创建工程、接入 vcpkg 依赖、查看 UML 架构图并一键编译运行
cmint new hello --yes
cd hello
cmint deps add fmt --yes
cmint tree
cmint run

# 3. 零锁死验证：随时一键脱离为纯标准 CMake 工程
cmint eject --yes
cmake --preset local && cmake --build --preset local
```

### 与主流方案对比

| 能力 | 纯 CMake + vcpkg | xmake | cmake-init | **cmint** |
|---|---|---|---|---|
| 纯标准 CMake + vcpkg（无新 DSL） | 是 | 否（`xmake.lua`） | 是 | **是** |
| 全生命周期治理（依赖/模块/测试/同步） | 纯手动 | 是 | 仅初始化 | **是** |
| 一键脱离为独立 CMake 工程（`eject`） | N/A | 否 | N/A | **是（`cmint eject`）** |
| 人类交互向导 + AI Agent `--yes --dry-run --json` | 否 | 部分 | 否 | **是 + 自动生成 `AGENTS.md`** |
| 开源协议 | BSD-3 | Apache-2.0 | Unlicense | **MIT** |

### 核心特性

- **零锁死一键脱离（`cmint eject`）**：底层生成标准 `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json`、`Vendors.cmake` 与 `Assets.cmake` 并保留 `cmake/User.cmake` 扩展点；随时执行 `cmint eject --yes` 可将全部托管模块迁回 `cmake/` 并删除 `.cmint/`，脱离后依然可直接 `cmake --preset` 编译、运行 `ctest` 并 `cmake --install` 导出 `Config.cmake`。
- **双轨外部依赖清晰分层（`deps` vs `vendor`）**：
  - **`cmint deps`**：专管 **vcpkg 包管理器依赖**（声明式 `vcpkg.json` + `find_package`，自动探测 `usage` 映射，测试专属依赖严格隔离不污染导出包）。
  - **`cmint vendor`**：专管 **本地/预编译外部库**（完全不依赖 vcpkg；支持同事交付的 `.dll`/`.lib`/`.so`/`.dylib`/`.a` + 头文件、本地纯头文件 SDK、自带 `CMakeLists.txt` 的本地源码子目录，以及**已安装带 `Config.cmake` 的本地 SDK 目录 `--type PREFIX`**，自动配置 `POST_BUILD` 动态库拷贝、Unix `BUILD_RPATH` 与 `install` 规则）。
- **覆盖日常 99% 的 C++ 工程治理痛点**：
  - **运行期资源文件托管（`--assets` / `--add-asset`）**：自动把 `assets/`、`shaders/`、`configs/` 拷贝到可执行文件/测试输出目录并随 `install` 打包。
  - **中大型编译加速与目标级属性**：预编译头（`--pch`）、Unity Build（`--unity-build`）、Windows GUI 子系统（`--gui` 隐藏黑框）、`--exceptions`/`--rtti`、按平台/编译器的 `--compile-options`/`--link-options`，以及条件/字符串编译宏（`win:`、`debug:`、`PUBLIC:`）。
  - **模板与头文件全生命周期**：`.tpp`/`.inl`/`.ipp` 模板实现分离、持久化模板 kit、普通类 ↔ 模板类互转、库级自动生成 `<prefix>/version.<ext>` 配置头、`set header-guard --migrate` 一键迁移。
  - **一键团队 CI 与自升级**：`cmint ci init` 一键生成跨平台 GitHub Actions 工作流、`add test --framework catch2|gtest` 快捷测试模板、`doctor --check-update` 与 `cmint upgrade` 自升级。
- **Human-first, Agent-ready**：所有多选项操作均提供带默认值的交互向导，且**与纯命令行 `--yes --dry-run --json` 结果严格一致**；配合 ASCII UML 依赖图（`cmint tree`）、`cmint status --sync`、原子回滚与自动生成的 `AGENTS.md`，人类和 AI 助手都能零门槛掌控工程。

---

## 目录导航

### 第一部分：按使用频率从低到高（工程生命周期）
- **低频（初始化 / 换机器 / 偶尔维护）**
  - [1. 安装与环境检查（`doctor`）](#1-安装与环境检查doctor)
  - [2. 本机工具链、构建模式与编译缓存（`local`）](#2-本机工具链构建模式与编译缓存local)
  - [3. 修改工程共享配置与团队依赖基线（`set` / `edit` / `baseline`）](#3-修改工程共享配置与团队依赖基线set--edit--baseline)
  - [4. 清理产物、安装与一键脱离（`clean` / `install` / `eject`）](#4-清理产物安装与一键脱离clean--install--eject)
- **中频（按迭代 / 按模块演进）**
  - [5. vcpkg 包依赖托管（`deps add` / `edit` / `list` / `remove`）](#5-vcpkg-包依赖托管deps-add--edit--list--remove)
  - [6. 本地与预编译外部库托管（`vendor add` / `edit` / `list` / `remove`）](#6-本地与预编译外部库托管vendor-add--edit--list--remove)
  - [7. 工程结构演进：target、kit、class、file 与安全重构](#7-工程结构演进targetkitclassfile-与安全重构)
  - [8. 架构关系图、托管边界与 `cmake/User.cmake`](#8-架构关系图托管边界与-cmakeusercmake)
- **高频（每天都在用的开发闭环）**
  - [9. 日常编译与一键运行（`run` / `build` / `configure` / `sync`）](#9-日常编译与一键运行run--build--configure--sync)
  - [10. 托管测试与独立测试隔离（`test` / `add test`）](#10-托管测试与独立测试隔离test--add-test)
  - [11. 代码格式化、静态检查与 Sanitizer 体检（`format` / `lint` / ASan / TSan）](#11-代码格式化静态检查与-sanitizer-体检format--lint--asan--tsan)
  - [12. VS Code 与 clangd 编辑器集成](#12-vs-code-与-clangd-编辑器集成)

### 第二部分：项目从简单到复杂实战用例
- [Level 1 · 极简单程序命令行工具（`app`）](#level-1--极简单程序命令行工具app)
- [Level 2 · 核心库 + 多可执行程序（`layered`）](#level-2--核心库--多可执行程序layered)
- [Level 3 · 可安装分发给外部工程消费的 C++ 库（`library`）](#level-3--可安装分发给外部工程消费的-c-库library)
- [Level 4 · 中大型多模块工程治理（多库 + 多应用 + kit 边界 + 测试隔离 + CI/脚本化）](#level-4--中大型多模块工程治理)

### 第三部分：参考与贡献
- [命令速查表](#命令速查表)
- [开发 `cmint` 与运行跨平台端到端回归测试](#开发-cmint-与运行跨平台端到端回归测试)

---

# 第一部分：按使用频率从低到高

> **提示**：以下所有操作已有项目的命令，只要你身处项目根目录或**任意子目录**（例如 `src/`、`apps/client/src/`），都无需传目录参数；需要从外部目录操作其他工程时，统一使用 `-C <目录>`（部分命令也兼容位置参数）。

---

## 1. 安装与环境检查（`doctor`）

### 一键安装（推荐）

- **macOS（Apple Silicon）/ Linux（x86_64、arm64）**：
  ```sh
  curl -fsSL https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.sh | sh
  ```
  *（可选环境变量：`CMINT_VERSION=0.1.0` 指定版本，`CMINT_INSTALL_DIR=~/.local/bin` 指定安装目录）*

- **Windows（PowerShell，x86_64 / arm64）**：
  ```powershell
  irm https://raw.githubusercontent.com/jacshuo/cmint/main/scripts/install.ps1 | iex
  ```

安装脚本会自动从 [Releases 页面](https://github.com/jacshuo/cmint/releases/latest) 拉取对应平台压缩包并对照 `SHA256SUMS.txt` 校验 SHA-256；你也可以手动下载压缩包后将 `bin` 加入 `PATH`。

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

### 前置依赖工具

| 工具 | 必须 | 用途 |
|---|---|---|
| CMake 3.28+ | 是 | 配置、构建、测试与安装 |
| Ninja | 是 | 并行构建后端 |
| C++ 编译器（MSVC / clang-cl / GCC / Clang） | 是 | 编译 C++17/20/23 |
| vcpkg（已 bootstrap） | 按需 | 引入第三方依赖时需要 |
| Git | 按需 | `new --git`、`baseline` 锁定依赖版本时需要 |
| clang-format / clang-tidy | 按需 | `format`、`lint` 代码质量门禁时需要 |
| ccache / sccache | 可选 | 编译缓存加速（由 `local --launcher` 托管） |

### 检查本机环境

```sh
# 检查系统架构、CMake/Ninja/Git/调试器、编译缓存 launcher、vcpkg 以及可用 C++ 编译器编号
cmint doctor

# 查看全部命令索引与版本
cmint --help
cmint --version

# 查询任意子命令帮助（两种等价写法）
cmint deps add --help
cmint help deps add
```

> `doctor` 会自动过滤 `ccache`/`sccache` 等 wrapper，并保留 `clang++`/`g++` 真实驱动名称，避免误选导致链接失败。

---

## 2. 本机工具链、构建模式与编译缓存（`local`）

**使用场景**：首次拉取团队仓库、换电脑、切换编译器、开启 Release/LTO 或编译缓存加速。  
本机配置保存在 `.cmint/local.json` 和 `CMakeUserPresets.json`（均已加入 `.gitignore`，不污染团队共享配置）。

```sh
# 交互式配置：选择编译器、构建类型、Sanitizer、LTO、vcpkg 根目录和 triplet
cmint local

# 全自动选择推荐工具链，尽量保留已有本机配置
cmint local --yes

# 按 doctor 输出的编号切换编译器，并开启编译缓存（自动选用 ccache 或 sccache）
cmint local --yes --toolchain 2 --launcher auto

# 切换到 Release 并启用检查后的 LTO
cmint local --yes --build-type Release --lto on

# 配置本机 vcpkg 路径（或 Windows 静态 triplet）
cmint local --yes --vcpkg-root ~/vcpkg
cmint local --yes --triplet arm64-windows-static   # Windows 静态依赖并匹配静态 CRT

# 清除某项覆盖（使用 '-'）
cmint local --yes --triplet - --launcher off
```

---

## 3. 修改工程共享配置与团队依赖基线（`set` / `edit` / `baseline`）

**使用场景**：调整团队共享的 C++ 标准、版本号、库链接类型、可执行目标列表，或锁定 vcpkg 依赖版本确保所有人与 CI 构建一致。

```sh
# 查看当前共享配置（JSON 格式，适合脚本读取）
cmint show

# 直接修改单个共享字段（免传路径；也可加 -C <目录> 或旧写法 set <目录> <字段> <值>）
cmint set standard 20
cmint set version 1.2.0
cmint set library-type SHARED        # STATIC 或 SHARED
cmint set header-guard pragma        # guard（#ifndef/#define，默认）或 pragma（#pragma once）；加 --migrate 可批量迁移已有头文件
cmint set apps client,server,admin   # 增删可执行目标
cmint set tests true                 # 开启/关闭托管测试
cmint set vcpkg true                 # 开启/关闭 vcpkg 集成

# 重新打开交互式向导一次调整多项设置（--dry-run 仅预览不写盘）
cmint edit
cmint edit --dry-run

# 锁定当前本机 vcpkg checkout 的 HEAD 作为团队 builtin-baseline
cmint baseline

# 清除固定基线
cmint set baseline -
```

> 所有写操作命令均支持 `--dry-run` 预览完整的文件写入/删除计划。

---

## 4. 清理产物、安装与一键脱离（`clean` / `install` / `eject`）

**使用场景**：切换 ABI/编译器后重置构建目录、安装 SDK 产物，或随时脱离 `cmint` 转为纯标准 CMake 工程。

```sh
# 预览将要删除的构建产物
cmint clean --dry-run

# 清理 build/ 和 compile_commands.json（保留 vcpkg_installed/ 避免重编第三方库）
cmint clean

# 彻底清理，连同 vcpkg_installed/ 一并删除
cmint clean --all

# 构建并安装库、头文件、可执行程序与 Config.cmake
cmint install --prefix ./sdk-out

# 一键脱离（预览 / 执行）：将 .cmint/cmake/ 迁回 cmake/ 并删除 .cmint/
cmint eject --dry-run
cmint eject --yes
```

---

## 5. vcpkg 包依赖托管（`deps add` / `edit` / `list` / `remove`）

**作用域与使用场景**：`cmint deps` **专用于 vcpkg 生态包**（通过 `vcpkg.json` 声明依赖，由 vcpkg 按平台/triplet 自动下载编译，并通过 `find_package(...)` 接入）。如果你想集成同事交付的预编译 `.dll`/`.lib`/`.so`/`.dylib`/`.a` + 头文件、闭源/本地纯头文件 SDK，或自带 `CMakeLists.txt` 的本地子目录，请使用下一节的 [`cmint vendor`](#6-本地与预编译外部库托管vendor-add--edit--list--remove)。

### 5.1 交互式安装（推荐）

```sh
# 1. 只需传包名（或省略包名进入交互输入）
cmint deps add fmt

# 终端会自动引导：
#   - 选择关联的一个或多个 target / kit（支持序号、名称、/关键词搜索、分页）
#   - 为关联的库 target 设置可见性（PRIVATE / PUBLIC；可执行目标自动设为 PRIVATE）
#   - 预览 ASCII 依赖计划 → 保存配置 → 自动调用 CMake/vcpkg 下载、编译并同步 compile_commands.json
```

支持 features 语法与非交互快捷方式：

```sh
# 带 feature 安装（引号避免 shell 展开中括号）
cmint deps add "spdlog[fmt]"
cmint deps add "spdlog[fmt]" --no-default-features --yes

# 一步指定目标与可见性（脚本/CI 推荐）
cmint deps add nlohmann-json --target core --scope PUBLIC --yes
cmint deps add fmt --kit http --scope PRIVATE --yes

# 仅更新配置，暂不立即触发编译（如批量添加多个包后再统一 build）
cmint deps add fmt --no-install --yes
```

> **内置映射 + 自动探测**：常见库（`fmt`、`spdlog`、`nlohmann-json`、`cli11`、`catch2`、`utfcpp`、`gtest`、`benchmark`、`yaml-cpp`、`tomlplusplus`、`magic-enum`、`asio`、`entt`、`glm`、`glfw3`、`sdl2`、`sdl3`、`imgui`、`sqlite3`、`curl`、`protobuf`）开箱即用。对于未内置的端口，交互模式会自动读取 `$VCPKG_ROOT/ports/<port>/usage` 探测推荐的 `find_package` 与 imported targets，只需回车确认即可；也支持显式传 `--package` / `--targets` / `--mode MODULE` 或 `--package -`（仅 manifest）。

### 5.2 ASCII 依赖链查看（`deps list`）

```sh
# 以 ASCII 依赖链图展示所有已安装依赖及其 target/kit 关联
cmint deps list

# 示例输出：
# Dependencies - 2 matches; page 1/1
#
#   [1] fmt  [package=fmt, mode=CONFIG, targets=fmt::fmt]
#       +- target: app_core [STATIC] (PUBLIC)
#       |  `- kit: http [public]
#       `- target: app [EXECUTABLE] (PRIVATE)

# 按关键词、target 或 kit 过滤，或导出 JSON 给脚本
cmint deps list --filter json
cmint deps list --target app_core
cmint deps list --kit http --json
```

### 5.3 交互式编辑依赖链（`deps edit`）

无需“先删再装”，随时可视化调整已有依赖：

```sh
# 先以 ASCII 图展示所有已安装依赖，选择后进入交互编辑菜单
cmint deps edit

# 直接编辑指定包
cmint deps edit fmt
```

交互菜单支持：
- **`add-link`**：额外添加某个 target 或 kit 依赖并设置 visibility
- **`edit-visibility`**：修改已有 target 的 `PRIVATE` / `PUBLIC`
- **`remove-link`**：取消某个 target 或 kit 的依赖链接（取消 target 时同步清理其下关联 kit）
- **`edit-mapping`**：修改 CMake `package`、`targets`、`mode`（`CONFIG`/`MODULE`）或 `features`（自动迁移已有链接）
- **`remove-package`**：彻底移除该包并清理全部引用
- **`save` / `cancel`**：确认保存并自动同步构建，或放弃更改保持原状

同样支持一行非交互编辑：

```sh
cmint deps edit fmt --add-kit cli --scope PRIVATE --yes
cmint deps edit fmt --target app_core --scope PUBLIC --yes
cmint deps edit fmt --remove-target demo --yes
```

### 5.4 移除依赖（`deps remove`）

```sh
# 交互式从 ASCII 依赖链中选择并确认移除
cmint deps remove

# 直接移除指定包（自动清理 vcpkg.json、CMake 映射及所有 target/kit 链接）
cmint deps remove fmt --yes
```

---

## 6. 本地与预编译外部库托管（`vendor add` / `edit` / `list` / `remove`）

**作用域与使用场景**：`cmint vendor` **专用于非 vcpkg 渠道的外部库**——包括同事或厂商交付的预编译二进制库（`.dll`/`.lib`、`.dylib`、`.so`、`.a` + 头文件）、本地纯头文件库（`INTERFACE`），以及自带 `CMakeLists.txt` 的本地源码子目录（`CMAKE`）。它**完全不依赖 vcpkg**，自动生成 `.cmint/cmake/Vendors.cmake`（含运行期动态库 `POST_BUILD` 自动拷贝与 `install` 规则），且在执行 `cmint eject` 后自动迁回 `cmake/Vendors.cmake`，保持 100% 标准纯 CMake。

### 6.1 `deps` 与 `vendor` 的精确语义边界

| 维度 | `cmint deps`（包管理器依赖） | `cmint vendor`（本地 / 预编译外部库） |
| :--- | :--- | :--- |
| **来源** | vcpkg 生态包（`fmt`、`spdlog`、`asio` 等） | 同事/厂商交付的 `.dll/.lib/.so/.dylib/.a` + 头文件、本地纯头文件 SDK、本地 CMake 子目录 |
| **底层 CMake 机制** | `vcpkg.json` + `Dependencies.cmake` 中的 `find_package(...)` | `Vendors.cmake` 中的 `add_library(... IMPORTED GLOBAL)` 或 `add_subdirectory(...)` |
| **是否依赖 vcpkg** | 必须开启 vcpkg（`vcpkg: true`） | **完全不依赖 vcpkg**（零 vcpkg 项目也可直接使用） |
| **运行期 DLL 拷贝与安装** | 由 vcpkg applocal 自动处理 | **自动生成**：`POST_BUILD` 拷到所有依赖它的可执行文件/测试 runner 旁 + `install(FILES ...)` |
| **UML 图标识（`cmint tree`）** | `<<vcpkg>>` | `<<vendor>>` |
| **`cmint eject` 脱离后** | 标准 `cmake/Dependencies.cmake` + `vcpkg.json` | 标准 `cmake/Vendors.cmake` + `third_party/` |

### 6.2 交互式与纯命令行接入（`vendor add`）

所有多选项操作均提供带默认值的交互向导，且与纯命令行（`--yes --json`）运行结果完全一致。导入的 CMake target 默认为 `vendor::<name>`（`CMAKE` 类型默认 `<name>::<name>`），也支持通过 `--cmake-target` 自定义：

```sh
# 1. 交互式向导（推荐）：依次引导类型、CMake 目标名、头文件/库/DLL 路径、是否拷贝到 third_party/、以及绑定 target/kit
cmint vendor add

# 2. 接入同事交付的 Windows 动态库（--copy 自动规整拷贝到 third_party/foo/{include,lib,bin}，并自动配置 POST_BUILD 拷贝 DLL 与 install）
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

# 3. 接入预编译静态库（STATIC）、本地纯头文件 SDK（INTERFACE）、本地 CMake 子目录（CMAKE）或已安装带 Config.cmake 的 SDK（PREFIX）
cmint vendor add math --type STATIC --include third_party/math/include --lib linux:third_party/math/libmath.a --yes
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add math_sdk --type PREFIX --prefix ../dist/math-sdk --package math_sdk --cmake-target math_sdk::core --copy --yes
```

### 6.3 查看、交互编辑多平台/多配置变体与移除（`vendor list` / `edit` / `remove`）

```sh
# 查看所有已登记的本地/预编译库及其 target/kit 链接图（支持 --filter / --target / --kit / --json）
cmint vendor list

# 交互式编辑菜单（add-link / remove-link / edit-visibility / edit-paths / remove-vendor）
cmint vendor edit foo

# 纯命令行补充 Windows Debug/Release 与 macOS dylib 多平台路径
cmint vendor edit foo \
  --lib win:debug:third_party/foo/lib/food.lib,win:release:third_party/foo/lib/foo.lib,macos:third_party/foo/lib/libfoo.dylib \
  --dll win:debug:third_party/foo/bin/food.dll,win:release:third_party/foo/bin/foo.dll \
  --yes

# 移除登记并自动清理全部 target/kit 链接（加 --delete-files 可同时删除 third_party/<name>/）
cmint vendor remove foo --delete-files --yes
```

---

## 7. 工程结构演进：target、kit、class、file 与安全重构

工程中的所有代码实体都遵循统一的三层关系：**`target`（编译单元：库/可执行程序/测试） → `kit`（模块目录，区分 `public`/`internal`） → `class` / `file`**。

所有增删改查都遵循同一套直观动词：`add` / `edit` / `remove` / `list`，省略名称时自动进入可搜索、分页的交互选择器（`/关键词` 搜索、`n`/`p` 翻页、`q` 取消）。

```sh
# 1. 管理 target（静态库、动态库、纯头文件 INTERFACE 库、可执行程序；所有库均自动生成 <prefix>/version.<ext> 配置头）
cmint add target network --type SHARED --namespace demo::net --yes
cmint add target protocol --type INTERFACE --defines PROTO_V2=1 --yes          # 纯头文件库，无需 .cxx
cmint add target cli --type EXECUTABLE --links network,protocol,demo_core --yes
cmint edit target network --type STATIC --warnings-as-errors true --yes        # 切换动静态库并开启 -Werror / /WX
cmint edit target network --add-define 'win:NOMINMAX,debug:ENABLE_TRACY=1,PUBLIC:APP_CHANNEL="dev"' --yes  # 条件宏/字符串宏/单宏可见性
cmint edit target network --define-scope 'debug:ENABLE_TRACY=PUBLIC' --yes     # 仅修改单个宏的可见性（不丢原值）
cmint edit target network --remove-define debug:ENABLE_TRACY --yes             # 按条件+宏名或纯宏名精准移除
cmint edit target network                                                      # 交互模式内置宏管理菜单（增/删/改可见性）
cmint edit target network --system-libs win:ws2_32,linux:pthread,framework:Foundation --yes
cmint edit target network --pch "<vector>,<string>" --unity-build true --exceptions false --rtti false --yes  # 预编译头 / Unity 加速 / 异常与 RTTI 开关
cmint edit target network --compile-options "clang:-Wno-unused-parameter,msvc:/wd4100" --link-options "unix:-Wl,--as-needed" --yes
cmint edit target cli --gui true --assets "assets,configs/app.json:configs/app.json" --yes                     # Windows GUI 无黑框 + 运行期资源拷贝与打包
cmint edit target cli --add-asset "shaders:shaders" --remove-asset "configs/app.json" --yes
cmint edit target cli --remove-link demo_core --add-link transport --yes       # 单独增删 target 依赖链接，无需重输完整 --links
cmint edit target network --name transport --namespace demo::transport --yes   # 改名并同步重命名引用、命名空间、include/<前缀>/、EXPORT/VERSION 宏与 include guard
cmint remove target demo_core --force --yes                                    # 强制删除 target 并自动解除所有依赖它的 target/kit 链接与关联测试

# 2. 管理 kit（target 内的模块，支持普通模块与持久化 --template 纯头文件模块）
cmint add kit http --target network --visibility public --yes
cmint add kit cache --target network --template --yes  # 持久化模板 kit，后续加类默认继承为模板类
cmint edit kit http --depends cache --yes              # 声明模块依赖（自动校验环与可见性）
cmint edit kit cache --visibility public --yes         # 内部模块升为公开模块，自动迁移头文件与导出宏

# 3. 管理 class（支持自定义模板参数、.tpp 实现分离，以及普通类 ↔ 模板类转换）
cmint add class Request --kit http --yes
cmint add class RingBuffer --kit cache --template-params "typename T, std::size_t N" --split-template --yes
cmint edit class Request --name HttpRequest --yes      # 同步改文件名、include guard、类名与源码引用
cmint edit class HttpRequest --template --yes          # 普通类 ↔ 模板类互转（自动维护 .cxx/.tpp 与 EXPORT 宏）

# 4. 管理 file（支持 .hxx/.cxx/.tpp/.inl/.ipp；支持空格/逗号批量增删；改名时自动重写直接 #include）
cmint add file parser.cxx lexer.cxx token.hxx --target cli --yes  # 批量添加（共享选项仅配一次，单次事务写入）
cmint add file detail.inl --target protocol --yes
cmint edit file parser --name token_parser.cxx --yes   # 支持大小写不敏感部分匹配
cmint remove file token_parser.cxx lexer.cxx --yes     # 批量删除；若仍有残留 #include 会列出具体文件与行号
cmint remove file token.hxx --force --yes              # 传入 --force 强制删除（交互模式下也可直接确认强删）

# 5. 分页浏览与检索（大项目不刷屏）
cmint list target
cmint list file --target network --filter http --page 1 --page-size 20
cmint list class --json
```

---

## 8. 架构关系图、托管边界与 `cmake/User.cmake`

```sh
# 查看完整 UML 架构与依赖图（超长时自动提示选择 1 完整展示 或 2 导出为 <名称>-depmap.txt）
cmint tree

# 大项目按单个 target、kit 或 file 聚焦查看相关依赖链（--file 会同时解析直接 #include）
cmint tree --target network
cmint tree --kit http
cmint tree --file main.cxx

# 直接导出依赖图到文本文件，或输出 JSON
cmint tree --target network -o network-depmap.txt
cmint tree --files
cmint tree --json
```

### 哪些文件归你编辑，哪些文件归 `cmint` 托管？

| 路径 | 所有权 | 说明 |
|---|---|---|
| `src/`、`include/`、`apps/`、`libraries/`、`tests/` 中的业务源码 | **用户所有** | 正常编码；改名/删除请用 `edit`/`remove` 命令保持清单同步 |
| `cmake/User.cmake` | **用户所有** | 兜底 CMake 扩展点，自动在顶层 `CMakeLists.txt` 末尾 `include(... OPTIONAL)` |
| `.clang-format`、`.clang-tidy`、`.clangd`、`README.md` | **用户所有** | 仅首次生成种子，后续修改永久保留 |
| `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json`、`.cmint/cmake/**` | **工具托管** | 由命令自动生成；若误手改，下次命令会自动覆盖并给出 `Warning` |
| `.cmint/project.json`、`.cmint/state.json` | **提交 Git** | 团队共享关系数据库，请与代码一起提交 |
| `.cmint/local.json`、`CMakeUserPresets.json`、`build/` | **Git 忽略** | 本机专用，不提交仓库 |

---

## 9. 日常编译与一键运行（`run` / `build` / `configure` / `sync`）

**每天使用频率最高的核心开发流**：

```sh
# 1. 增量编译并运行可执行程序（单可执行目标直接运行，多目标时交互选择）
cmint run

# 指定目标并向程序透传参数（'--' 之后的所有参数原样传给你的程序，包括 --help）
cmint run server -- --port 8080 --verbose

# 仅运行已编译好的二进制，跳过构建
cmint run --no-build -- --help

# 2. 完整刷新配置并构建全部目标
cmint build

# 3. 仅刷新 CMake 配置并同步根目录 compile_commands.json（给 clangd / IDE 用）
cmint configure
cmint sync
```

> `cmint run` 在已有 `build/local/CMakeCache.txt` 时执行**秒级增量构建**（仅构建该目标及其依赖），首次运行或 `clean` 后自动先配置再构建，并原样透传子进程的退出码。

---

## 10. 托管测试与独立测试隔离（`test` / `add test`）

```sh
# 编译并运行全部已启用的测试
cmint test

# 仅编译并运行单个测试（支持模糊名或 --select 交互选择）
cmint test --name parser
cmint test --select

# 添加独立 C++ 单元测试（--framework 支持 plain / catch2 / gtest，交互模式自动探测已装框架）
cmint add test parser-unit --target my_core --type unit --framework catch2 --yes

# 一键生成跨平台 GitHub Actions CI 工作流（交互向导或纯命令行）
cmint ci init --platforms ubuntu,macos,windows --format-check --install-check --yes

# 工具版本自检与一键自升级（自动 SHA-256 校验）
cmint doctor --check-update
cmint upgrade --check
cmint upgrade

# 添加命令测试（直接运行已有可执行程序，按退出码判定）
cmint add test cli-smoke --target my_cli --type command --yes

# 调整测试参数、超时或临时禁用
cmint edit test cli-smoke --args '["--version"]' --timeout 15 --yes
cmint edit test cli-smoke --enabled false --yes

# 为测试 runner 单独接入 Catch2（测试专属依赖不会污染业务库的 PackageConfig.cmake！）
cmint deps add catch2 --package Catch2 --targets Catch2::Catch2WithMain --target parser-unit --yes
```

---

## 11. 代码格式化、静态检查与 Sanitizer 体检（`format` / `lint` / ASan / TSan）

```sh
# 格式化所有已登记的业务源码（--check 只检查不改文件，适合 CI）
cmint format
cmint format --check

# 先构建再按真实编译数据库运行 clang-tidy
cmint lint

# Linux / macOS：开启 ASan + UBSan 排查内存越界与未定义行为
cmint local --yes --build-type Debug --sanitizer address --lto off
cmint test

# Linux / macOS：开启 TSan 排查并发数据竞争
cmint local --yes --build-type Debug --sanitizer thread
cmint test

# 排查完成后恢复普通 Debug
cmint local --yes --sanitizer none
```

> 也可以直接用原生 CMake 预设（如 `cmake --preset linux-clang-asan`）在独立 `build/<preset>` 目录中并存多个构建配置，互不覆盖。

---

## 12. VS Code 与 clangd 编辑器集成

`cmint local` 与 `configure` / `build` 会自动生成并维护：
- `CMakeUserPresets.json`（VS Code CMake Tools 直接选择 `local` 预设）
- `.vscode/settings.json` 与 `.vscode/launch.json`（一键 F5 调试）
- 项目根目录 `compile_commands.json` + `.clangd`（打开即享精准补全、跳转与诊断，无需手配路径）

---

# 第二部分：项目从简单到复杂实战用例

以下四个完整演练覆盖从最小工具到大型多模块 C++ 工程的真实成长路径。

---

## Level 1 · 极简单程序命令行工具（`app`）

**适用场景**：个人小工具、算法实验、单个 CLI 程序，不需要拆分库。

```sh
# 1. 一键生成 C++23 单程序工程并初始化 Git
cmint new ./wordcount --yes --layout app --git
cd wordcount

# 2. 直接编译运行
cmint run

# 3. 引入 fmt 格式化输出（交互选 target:wordcount，自动下载编译）
cmint deps add fmt

# 4. 改完 src/main.cxx 后直接增量编译运行并传入命令行参数
cmint run -- --file README.md
```

生成目录简洁干净：
```text
wordcount/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── cmake/User.cmake
└── src/main.cxx
```

---

## Level 2 · 核心库 + 多可执行程序（`layered`）

**适用场景**：桌面端 + 后台服务、客户端 + 服务端、主程序 + 辅助 CLI 共用一套核心业务逻辑。

```sh
# 1. 创建分层工程：默认生成 suite_core 核心库 + client、server 两个程序 + 初始测试
cmint new ./suite --yes --layout layered --apps client,server --tests --git
cd suite

# 2. 在核心库下按模块组织代码
cmint add kit protocol --target suite_core --visibility public --yes
cmint add class Packet --kit protocol --yes

# 3. 交互式接入 nlohmann-json，关联到 protocol kit（自动链接 suite_core）并设为 PUBLIC
cmint deps add nlohmann-json
# （若后续发现只需内部使用，用 deps edit 实时改成 PRIVATE，无需删包重装）
cmint deps edit nlohmann-json

# 4. 即使切进深层源码目录，依然可以直接运行、测试、加文件
cd apps/client/src
cmint run client -- --connect 127.0.0.1:9000
cmint test
```

---

## Level 3 · 可安装分发给外部工程消费的 C++ 库（`library`）

**适用场景**：SDK、公共基础库，需要生成规范的头文件导出宏、版本信息与 `find_package` 配置。

```sh
# 1. 创建纯库工程（静态库，带冒烟测试）
cmint new ./math-kit --yes --layout library --namespace math_kit --tests
cd math-kit

# 2. 添加公开模块与类（自动生成 MATH_KIT_EXPORT 导出宏与公共头文件安装规则）
cmint add kit geometry --target math_kit_core --visibility public --yes
cmint add class Vector3 --kit geometry --yes

# 3. 若公开头文件依赖 fmt，设为 PUBLIC（会自动写入 PackageConfig.cmake.in 的 find_dependency）
cmint deps add fmt --target math_kit_core --scope PUBLIC --yes

# 4. 按需切换为动态库并运行测试验证符号导出
cmint set library-type SHARED
cmint test

# 5. 安装为可分发的 SDK（默认安装到 dist/<project>，也可用 --prefix 指定目录）
cmint install --prefix ./dist/math-kit-sdk
```

外部消费工程的 `CMakeLists.txt` 只需 3 行即可链接：
```cmake
find_package(math_kit CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE math_kit::core)
```

---

## Level 4 · 中大型多模块工程治理

**适用场景**：多团队协作、多个内部库与可执行入口、严格区分公开/内部模块边界、独立测试集与 CI 门禁。

```sh
# 1. 创建基础工程并开启编译缓存加速
cmint new ./engine --yes --layout layered --apps editor,headless --tests --git
cd engine
cmint local --yes --launcher auto

# 2. 拆分多个独立库 target（自动检测并阻止循环依赖）
cmint add target storage --type STATIC --namespace engine::storage --yes
cmint add target network --type SHARED --namespace engine::net --links storage --scope PRIVATE --yes
cmint edit target editor --links engine_core,network --yes

# 3. 严格划分 kit 公开/内部可见性边界
cmint add kit rpc --target network --visibility public --yes
cmint add kit socket_pool --target network --visibility internal --yes   # 外部 target 无法依赖内部 kit
cmint edit kit rpc --depends socket_pool --yes

# 4. 为不同模块精细绑定第三方依赖，并锁定团队 baseline
cmint deps add "spdlog[fmt]" --target storage --scope PRIVATE --yes
cmint deps add nlohmann-json --kit rpc --scope PUBLIC --yes
cmint baseline                                # 锁定 vcpkg 提交哈希，确保全员与 CI 版本一致

# 5. 为核心模块建立独立单元测试（绑定 Catch2，完全隔离不泄漏到发行包）
cmint add test rpc-tests --target network --type unit --yes
cmint deps add catch2 --package Catch2 --targets Catch2::Catch2WithMain --target rpc-tests --yes

# 6. 检视完整架构与依赖链
cmint tree
cmint deps list

# 7. 本地/CI 质量门禁
cmint format --check
cmint lint
cmint test
```

---

# 命令速查表

| 类别 | 命令 | 说明 |
|---|---|---|
| **环境与工具链** | `cmint doctor [--check-update]` | 检查本机编译器、CMake/Ninja/Git、launcher、vcpkg 及 cmint 最新版本 |
| | `cmint upgrade [--check] [--version]` | 检查或一键升级 cmint 到最新版本（带 SHA-256 校验） |
| | `cmint local [目录]` | 配置本机工具链、构建类型、Sanitizer、LTO、vcpkg 与 `--launcher` |
| **工程创建与设置** | `cmint new [目录]` | 向导/非交互创建工程（`--layout app\|layered\|library`） |
| | `cmint show [目录]` | 输出共享配置 JSON |
| | `cmint edit [目录]` | 向导式修改共享配置 |
| | `cmint set <字段> <值>` | 精确修改单个共享设置（`header-guard` 支持 `--migrate` 批量迁移） |
| | `cmint ci init` | 一键生成 GitHub Actions 跨平台 CI 工作流（向导或纯 CLI） |
| | `cmint status [--sync]` | 扫描磁盘未登记源码、缺失文件、未链接依赖与 baseline，支持一键同步 |
| | `cmint eject [--dry-run] [--yes]` | 一键脱离为 100% 独立标准 CMake 工程并删除 `.cmint/` |
| **vcpkg 包依赖（`deps`）** | `cmint deps list` | ASCII vcpkg 依赖链展示（支持 `--filter`/`--target`/`--kit`/`--json`） |
| | `cmint deps add [端口]` | 交互式关联 target/kit 与 visibility，保存后自动安装编译 |
| | `cmint deps edit [端口]` | ASCII 依赖链交互编辑（增删链接、改 visibility、改映射、卸载） |
| | `cmint deps remove [端口...]` | 批量或单个移除 vcpkg 依赖并清理所有 target/kit 链接 |
| | `cmint baseline [目录]` | 锁定当前 vcpkg HEAD 为团队 `builtin-baseline` |
| **本地/预编译库（`vendor`）** | `cmint vendor list` | 展示已接入的本地/预编译外部库（`SHARED`/`STATIC`/`INTERFACE`/`CMAKE`/`PREFIX`）与绑定图 |
| | `cmint vendor add [名称]` | 交互/命令行接入 `.dll`/`.lib`/`.so`/`.dylib`/`.a`、纯头文件 SDK 或本地 CMake 子目录 |
| | `cmint vendor edit [名称]` | 交互/命令行编辑路径、多平台/配置变体、`--cmake-target`、宏或 target/kit 链接 |
| | `cmint vendor remove [名称...]` | 批量或单个移除外部库并清理全部链接（`--delete-files` 同步清理 `third_party/<名称>/`） |
| **结构与测试** | `cmint add\|edit\|remove\|list target\|kit\|class\|file\|test` | 统一管理工程结构、重构改名与托管测试（支持批量 `add`/`remove`、`--force` 强删、分页与 `--json`） |
| | `cmint tree [目录]` | 输出工程架构关系图（`--files`、`--json`） |
| **日常开发闭环** | `cmint run [目标] [-- 参数...]` | 增量构建并运行可执行目标（透传参数与退出码） |
| | `cmint build [目录]` | 刷新配置并构建全部目标 |
| | `cmint test [目录]` | 编译并运行 CTest（支持 `--name`、`--select`） |
| | `cmint configure [目录]` / `sync [目录]` | 刷新 CMake 配置并同步根目录 `compile_commands.json` |
| | `cmint clean [--all]` | 清理 `build/` 和 `compile_commands.json`（`--all` 含 `vcpkg_installed/`） |
| | `cmint install [--prefix 路径]` | 构建并安装库、头文件、可执行程序与 `Config.cmake` |
| **质量检查** | `cmint format [--check]` | 使用 `clang-format` 格式化或校验已登记源码 |
| | `cmint lint` | 构建并运行 `clang-tidy` 静态分析 |
| **帮助** | `cmint help [命令路径]` | 查询任意子命令帮助（等价于 `<命令> --help`） |

---

# 开发 `cmint` 与运行跨平台端到端回归测试

仓库保留跨平台单元测试、CLI 测试、集成测试与全量端到端测试脚本。**新增功能或修复回归时，应同步补充测试用例并跑通全部检查。**

### 1. 编译与 CTest 基础测试（Windows / Linux / macOS）

```sh
# 配置并编译（按平台选用 CMakePresets.json 中的预设：macos / linux / windows / windows-arm64）
cmake --preset macos
cmake --build --preset macos --parallel

# 运行单元测试、CLI 测试与生成工程编译/安装/消费集成测试
ctest --test-dir build/macos --output-on-failure --no-tests=error
```

### 2. 全量端到端回归测试（自动覆盖全部公开子命令 + 真实 vcpkg 安装编译）

**macOS / Linux（[tests/e2e.sh](tests/e2e.sh)）**：

```sh
# 已设置 VCPKG_ROOT 时直接运行
./tests/e2e.sh --cli ./build/macos/cmint

# 或显式指定 vcpkg 路径、工具链编号与报告输出路径
./tests/e2e.sh --cli ./build/macos/cmint --vcpkg-root ~/vcpkg --report build/e2e-results.json
```

**Windows（[tests/e2e.ps1](tests/e2e.ps1)）**：

```powershell
# PowerShell 7；已设置 VCPKG_ROOT 时可省略 -VcpkgRoot
pwsh -NoProfile -File .\tests\e2e.ps1 -Cli .\build\windows\cmint.exe
```

端到端脚本会在临时目录（含空格路径）完整演练所有公开子命令、交互选择与取消、异常输入与依赖环拦截、symlink/junction 防护、并发锁、文件自愈、真实 `vcpkg` 安装编译、格式化与静态分析，并校验每一个末级子命令都至少成功执行一次；测试结束后自动清理临时目录并输出结构化 JSON 报告 `build/e2e-results.json`。
