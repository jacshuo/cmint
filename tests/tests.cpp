#include "cmint/scaffold.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
using namespace cmint;
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
template<class Function>
void rejects(Function operation, const std::string& expected) {
    try {
        operation();
    } catch (const std::exception& error) {
        check(std::string(error.what()).find(expected) != std::string::npos,
              "Unexpected error: " + std::string(error.what()));
        return;
    }
    throw std::runtime_error("Expected failure: " + expected);
}
void write(const fs::path& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary);
    output << content;
    if (!output) throw std::runtime_error("Test fixture write failed");
}

void interactive_choices() {
    const auto session = [](const std::string& text, const auto& operation) {
        std::istringstream input(text);
        std::ostringstream output;
        const auto old_state = std::cin.rdstate();
        auto* old_in = std::cin.rdbuf(input.rdbuf());
        auto* old_out = std::cout.rdbuf(output.rdbuf());
        struct Restore {
            std::streambuf *in, *out;
            std::ios::iostate state;
            ~Restore() {
                std::cin.rdbuf(in);
                std::cin.clear(state);
                std::cout.rdbuf(out);
            }
        } restore{old_in, old_out, old_state};
        operation();
        return output.str();
    };
    session("/clang\n1\n", [] {
        check(pick({"1", "2"}, "Toolchain", "", "1", false, {},
                   {{"1", "MSVC"}, {"2", "Clang"}}) == "2",
              "Filtered row number must select the displayed toolchain, not an unfiltered ID");
    });
    session("\n", [] {
        check(pick({"n", "p"}, "Names", "", "n") == "n", "Default name must not trigger navigation");
    });
    const auto compact = session("23\n", [] {
        check(pick({"17", "20", "23"}, "Standard") == "23", "Numeric values must remain usable");
    });
    check(compact.find("page 1/1") == std::string::npos &&
          compact.find("matches") == std::string::npos &&
          compact.find("n/p page") == std::string::npos &&
          compact.find("/text to search") == std::string::npos,
          "Single-page unfiltered picker should hide paging and search chrome");
    std::vector<std::string> choices;
    for (int i = 1; i <= 25; ++i) choices.push_back("item" + std::to_string(i));
    const auto pages = session("n\np\nn\n999\n13,item2\n", [&] {
        check(pick(choices, "Multiple", "", "-", true) == "item13,item2",
              "Multi-selection must support current-page numbers and names from other pages");
    });
    check(pages.find("page 2/3") != std::string::npos &&
          pages.find("n/p page") != std::string::npos &&
          pages.find("/text to search") != std::string::npos &&
          pages.find("Select a number") != std::string::npos,
          "Paging and invalid-number feedback missing");
    session("q\n", [] { rejects([] { confirm("Continue", true); }, "Cancelled"); });
    session("", [] { rejects([] { pick({"one"}, "Empty input"); }, "Input ended"); });
}

void exercise(const fs::path& root) {
    auto config = default_config("hello-world");
    config.erase("headerExtension");
    config.erase("sourceExtension");
    config["tests"] = true;
    validate_config(config);
    auto invalid = config;
    invalid["apps"] = {"../escape"};
    rejects([&] { validate_config(invalid); }, "Invalid");
    invalid = config;
    invalid["namespace"] = "class";
    rejects([&] { validate_config(invalid); }, "keyword");
    invalid = config;
    invalid["name"] = "con";
    rejects([&] { validate_config(invalid); }, "Reserved");
    rejects([&] { dependency("some-unknown-port"); }, "mapping");

    auto dep = dependency("fmt[header-only]");
    check(dep.at("features") == Json::array({"header-only"}), "Feature parsing");
    config["vcpkg"] = true;
    config["dependencies"].push_back(dep);
    auto generated = render_shared(config);
    auto manifest = Json::parse(generated.at("vcpkg.json"));
    check(manifest.at("dependencies").at(0).at("name") == "fmt", "Manifest port");
    check(generated.at(".cmint/cmake/Dependencies.cmake").find("find_package(fmt CONFIG REQUIRED)") != std::string::npos &&
              generated.at(".cmint/cmake/targets/hello_world_core.cmake").find("fmt::fmt") != std::string::npos,
          "CMake link mapping");
    config["dependencies"].push_back(dependency("zlib", "ZLIB", "ZLIB::ZLIB", "PUBLIC", "MODULE"));
    generated = render_shared(config);
    check(generated.at(".cmint/cmake/Dependencies.cmake").find("find_package(ZLIB MODULE REQUIRED)") != std::string::npos,
          "MODULE package lookup");
    check(generated.at(".cmint/cmake/PackageConfig.cmake.in").find("find_dependency(ZLIB MODULE)") != std::string::npos,
          "Installed package must retain MODULE dependency lookup");
    invalid = config;
    invalid["dependencies"][0]["targets"] = {"fmt::fmt);file(REMOVE"};
    rejects([&] { validate_config(invalid); }, "Invalid CMake");
    {
        auto graph_cfg = config;
        initialize_structure(graph_cfg);
        graph_cfg["kits"].push_back({{"name", "net"}, {"target", "hello_world_core"},
            {"visibility", "public"}, {"namespace", "hello_world::net"},
            {"depends", Json::array()}, {"packages", Json::array({"fmt"})}});
        validate_config(graph_cfg);
        const auto graph = render_dependency_graph(graph_cfg);
        check(graph.find("fmt") != std::string::npos &&
              graph.find("target: hello_world_core") != std::string::npos &&
              graph.find("kit: net") != std::string::npos,
              "ASCII dependency graph must include port, target and kit");
        auto bad_kit = graph_cfg;
        bad_kit["kits"][0]["packages"] = Json::array({"missing-port"});
        rejects([&] { validate_config(bad_kit); }, "unknown dependency");
        auto unlinked_kit = graph_cfg;
        unlinked_kit["targets"][0]["links"] = Json::array();
        unlinked_kit["targets"][0]["linkScopes"] = Json::object();
        rejects([&] { validate_config(unlinked_kit); }, "to link fmt::fmt");
    }

    Json local{{"host", "Windows"}, {"family", "msvc"}, {"compiler", "C:/fake/cl.exe"},
        {"architecture", "arm64"}, {"ninja", "C:/fake/ninja.exe"}, {"environment", Json::object()},
        {"vcpkgRoot", "C:/vcpkg"}, {"triplet", ""}, {"buildType", "Debug"}, {"sanitizer", "none"}, {"lto", false}};
    const auto local_files = render_local(config, local);
    const auto user = Json::parse(local_files.at("CMakeUserPresets.json"));
    check(user["configurePresets"][0]["cacheVariables"]["VCPKG_TARGET_TRIPLET"] == "arm64-windows",
          "Native arm64 triplet");
    check(user["configurePresets"][0]["architecture"]["value"] == "arm64", "Native preset architecture");
    const auto settings = Json::parse(local_files.at(".vscode/settings.json"), nullptr, true, true);
    check(settings.at("cmake.copyCompileCommands") == "${workspaceFolder}/compile_commands.json" &&
          settings.at("C_Cpp.default.compileCommands") == settings.at("cmake.copyCompileCommands") &&
          !settings.contains("clangd.arguments"),
          "Editors must share the database copied from the active preset");
    const auto win_dbg_cfg = settings.at("cmake.debugConfig");
    check(win_dbg_cfg.at("type") == "cppvsdbg", "Windows cmake.debugConfig must use cppvsdbg");
    for (const auto* forbidden : {"program", "cwd", "args", "request", "preLaunchTask"}) {
        check(!win_dbg_cfg.contains(forbidden), std::string("cmake.debugConfig must not set ") + forbidden);
    }
    const auto win_launch = Json::parse(local_files.at(".vscode/launch.json"), nullptr, true, true);
    check(win_launch.at("configurations").at(0).at("type") == "cppvsdbg",
          "Windows launch.json must match cmake.debugConfig");

    // Debugger resolution matrix across platforms.
    {
        DebuggerEnvironment env;
        env.host = "Darwin";
        env.family = "clang";
        env.has_codelldb = true;
        env.has_lldb_dap_ext = true;
        env.lldb_dap_path = "/usr/bin/lldb-dap";
        env.has_cpptools = true;
        auto info = resolve_debugger(env);
        check(info.kind == "codelldb" && info.path.empty() && info.warning.empty(),
              "Darwin must prefer CodeLLDB when installed");

        env.has_codelldb = false;
        info = resolve_debugger(env);
        check(info.kind == "lldb-dap" && info.path == "/usr/bin/lldb-dap" && info.warning.empty(),
              "Darwin must fall back to verified lldb-dap when CodeLLDB is absent");

        env.lldb_dap_path.clear();
        info = resolve_debugger(env);
        check(info.kind == "none" && !info.warning.empty() &&
              info.warning.find("lldb-dap") != std::string::npos,
              "Darwin must warn when lldb-dap extension lacks a working binary");

        env.has_lldb_dap_ext = false;
        info = resolve_debugger(env);
        check(info.kind == "none" && !info.warning.empty() &&
              info.warning.find("vadimcn.vscode-lldb") != std::string::npos,
              "Darwin with cpptools only must warn instead of selecting lldb-mi");

        env = {};
        env.host = "Linux";
        env.family = "gcc";
        env.gdb_path = "/usr/bin/gdb";
        env.has_cpptools = true;
        info = resolve_debugger(env);
        check(info.kind == "gdb" && info.path == "/usr/bin/gdb" && info.warning.empty(),
              "Linux must prefer gdb when cpptools is installed");

        env.gdb_path.clear();
        env.has_cpptools = false;
        env.has_codelldb = true;
        info = resolve_debugger(env);
        check(info.kind == "codelldb" && info.warning.empty(),
              "Linux must fall back to CodeLLDB when gdb is missing");

        env.has_codelldb = false;
        env.gdb_path = "/usr/bin/gdb";
        env.has_vscode_extensions_dir = true;
        info = resolve_debugger(env);
        check(info.kind == "gdb" && !info.warning.empty() &&
              info.warning.find("ms-vscode.cpptools") != std::string::npos,
              "Linux with gdb but no cpptools must warn when VS Code extensions dir exists");

        env.gdb_path.clear();
        info = resolve_debugger(env);
        check(info.kind == "none" && !info.warning.empty(),
              "Linux without gdb or LLDB adapter must warn");

        env = {};
        env.host = "Windows";
        env.family = "msvc";
        env.has_cpptools = true;
        info = resolve_debugger(env);
        check(info.kind == "cppvsdbg" && info.warning.empty(),
              "Windows must prefer cppvsdbg when cpptools is installed");

        env.has_cpptools = false;
        env.has_codelldb = true;
        info = resolve_debugger(env);
        check(info.kind == "codelldb" && info.warning.empty(),
              "Windows must fall back to CodeLLDB when cpptools is absent");

        env.has_codelldb = false;
        info = resolve_debugger(env);
        check(info.kind == "none" && !info.warning.empty(),
              "Windows without any debug adapter must warn");
    }

    // render_local() debugger generation for Darwin (codelldb, lldb-dap, none), Linux (gdb), and invalid.
    {
        auto contains_rec = [](const Json& ext, const std::string& id) {
            const auto& recs = ext.at("recommendations");
            return std::find(recs.begin(), recs.end(), id) != recs.end();
        };
        auto check_no_target_fields = [](const Json& cfg, const std::string& ctx) {
            for (const auto* forbidden : {"program", "cwd", "args", "request", "preLaunchTask"}) {
                check(!cfg.contains(forbidden), ctx + " must not set " + forbidden);
            }
        };

        Json darwin_local{{"host", "Darwin"}, {"family", "clang"}, {"compiler", "/usr/bin/clang++"},
            {"architecture", "arm64"}, {"ninja", "/usr/bin/ninja"}, {"environment", Json::object()},
            {"vcpkgRoot", ""}, {"triplet", ""}, {"buildType", "Debug"}, {"sanitizer", "none"}, {"lto", false},
            {"debugger", "codelldb"}, {"debuggerPath", ""}};
        auto files = render_local(config, darwin_local);
        auto st = Json::parse(files.at(".vscode/settings.json"), nullptr, true, true);
        auto ln = Json::parse(files.at(".vscode/launch.json"), nullptr, true, true);
        auto ex = Json::parse(files.at(".vscode/extensions.json"), nullptr, true, true);
        check(st.at("cmake.debugConfig").at("type") == "lldb" &&
              st.at("cmake.debugConfig").at("env").at("ASAN_OPTIONS") == "detect_leaks=0",
              "Darwin CodeLLDB cmake.debugConfig mismatch");
        check_no_target_fields(st.at("cmake.debugConfig"), "Darwin CodeLLDB cmake.debugConfig");
        check(ln.at("configurations").at(0).at("type") == "lldb" &&
              ln.at("configurations").at(0).at("env").at("ASAN_OPTIONS") == "detect_leaks=0" &&
              contains_rec(ex, "vadimcn.vscode-lldb"),
              "Darwin CodeLLDB launch/extensions mismatch");

        darwin_local["debugger"] = "lldb-dap";
        darwin_local["debuggerPath"] = "/Applications/Xcode.app/Contents/Developer/usr/bin/lldb-dap";
        files = render_local(config, darwin_local);
        st = Json::parse(files.at(".vscode/settings.json"), nullptr, true, true);
        ln = Json::parse(files.at(".vscode/launch.json"), nullptr, true, true);
        ex = Json::parse(files.at(".vscode/extensions.json"), nullptr, true, true);
        check(st.at("cmake.debugConfig").at("type") == "lldb-dap" &&
              st.at("cmake.debugConfig").at("debugAdapterExecutable") == darwin_local["debuggerPath"] &&
              st.at("cmake.debugConfig").at("env").at("ASAN_OPTIONS") == "detect_leaks=0" &&
              st.at("lldb-dap.executable-path") == darwin_local["debuggerPath"],
              "Darwin lldb-dap settings mismatch");
        check_no_target_fields(st.at("cmake.debugConfig"), "Darwin lldb-dap cmake.debugConfig");
        check(ln.at("configurations").at(0).at("type") == "lldb-dap" &&
              ln.at("configurations").at(0).at("debugAdapterExecutable") == darwin_local["debuggerPath"] &&
              contains_rec(ex, "llvm-vs-code-extensions.lldb-dap"),
              "Darwin lldb-dap launch/extensions mismatch");

        darwin_local["debugger"] = "none";
        darwin_local["debuggerPath"] = "";
        files = render_local(config, darwin_local);
        st = Json::parse(files.at(".vscode/settings.json"), nullptr, true, true);
        check(st.at("cmake.debugConfig").at("type") == "lldb",
              "Darwin debugger=none must still default cmake.debugConfig to lldb, not cppdbg");

        darwin_local["debugger"] = "bogus-debugger";
        rejects([&] { render_local(config, darwin_local); }, "Unsupported debugger kind");

        Json linux_local{{"host", "Linux"}, {"family", "gcc"}, {"compiler", "/usr/bin/g++"},
            {"architecture", "x64"}, {"ninja", "/usr/bin/ninja"}, {"environment", Json::object()},
            {"vcpkgRoot", ""}, {"triplet", ""}, {"buildType", "Debug"}, {"sanitizer", "none"}, {"lto", false},
            {"debugger", "gdb"}, {"debuggerPath", "/usr/bin/gdb"}};
        files = render_local(config, linux_local);
        st = Json::parse(files.at(".vscode/settings.json"), nullptr, true, true);
        ln = Json::parse(files.at(".vscode/launch.json"), nullptr, true, true);
        check(st.at("cmake.debugConfig").at("type") == "cppdbg" &&
              st.at("cmake.debugConfig").at("MIMode") == "gdb" &&
              st.at("cmake.debugConfig").at("miDebuggerPath") == "/usr/bin/gdb" &&
              st.at("cmake.debugConfig").at("environment").at(0).at("name") == "ASAN_OPTIONS" &&
              st.at("cmake.debugConfig").at("environment").at(0).at("value") == "detect_leaks=0" &&
              st.at("cmake.debugConfig").at("setupCommands").at(0).at("text") == "-enable-pretty-printing",
              "Linux gdb cmake.debugConfig mismatch");
        check_no_target_fields(st.at("cmake.debugConfig"), "Linux gdb cmake.debugConfig");
        check(ln.at("configurations").at(0).at("type") == "cppdbg" &&
              ln.at("configurations").at(0).at("miDebuggerPath") == "/usr/bin/gdb",
              "Linux gdb launch.json mismatch");
    }
    local["sanitizer"] = "thread";
    rejects([&] { render_local(config, local); }, "Windows sanitizer");
    local["sanitizer"] = "none";
    local["triplet"] = "arm64-windows-static";
    const auto static_user = Json::parse(render_local(config, local).at("CMakeUserPresets.json"));
    check(static_user["configurePresets"][0]["cacheVariables"].contains("CMAKE_MSVC_RUNTIME_LIBRARY"),
          "Static vcpkg triplet matches CRT");

    config["vcpkg"] = false;
    config["dependencies"] = Json::array();
    save_project(root, config, Json::object(), true, true);
    check(!fs::exists(root), "Dry-run must not create destination");
    save_project(root, config, Json::object(), true, false);
    const auto clangd = root / ".clangd";
    const auto root_database = "CompileFlags:\n  CompilationDatabase: .\n";
    check(read_text(clangd) == root_database, "New clangd configuration must use the project root");
    write(clangd, "CompileFlags:\r\n  CompilationDatabase: build/local\r\n");
    const auto source = root / "src/hello_world_core.cpp";
    const auto user_code = read_text(source) + "\n// User-owned code\n";
    write(source, user_code);
    config["standard"] = 20;
    save_project(root, config, Json::object(), false, false);
    check(read_text(clangd) == root_database, "Refresh must migrate the untouched legacy clangd config");
    check(read_text(source) == user_code, "Source overwritten by reconfiguration");
    check(read_text(root / ".cmint/cmake/targets/hello_world_core.cmake").find("cxx_std_20") != std::string::npos, "Standard not updated");
    const auto custom_clangd = "CompileFlags:\n  CompilationDatabase: build/my-preset\n";
    write(clangd, custom_clangd);
    config["apps"] = {"client", "server"};
    save_project(root, config, Json::object(), false, false);
    check(read_text(clangd) == custom_clangd, "Refresh must preserve a customized clangd config");
    check(fs::exists(root / "apps/client/src/main.cpp") && fs::exists(root / "apps/server/src/main.cpp"), "New app seeds");
    check(fs::exists(root / "apps/hello-world/src/main.cpp"), "Old user source must remain");
    check(!fs::exists(root / ".cmint/cmake/targets/hello-world.cmake"), "Old managed target must be removed");

    config["tests"] = false;
    save_project(root, config, Json::object(), false, false);
    check(fs::exists(root / "tests/smoke.cpp") && !fs::exists(root / ".cmint/cmake/Tests.cmake"),
          "Disabling tests must retain test source but remove managed target");
    const auto old_state = read_text(root / ".cmint/state.json");
    auto preview = config;
    preview["version"] = "2.0.0";
    save_project(root, preview, Json::object(), false, true);
    check(read_text(root / ".cmint/state.json") == old_state, "Dry-run changed an existing project");

    const auto machine_root = root / "machine-project";
    save_project(machine_root, config, local, true, false);
    write(machine_root / ".vscode/settings.json", "{ \"userSetting\": true }\n");
    local["buildType"] = "Release";
    save_project(machine_root, config, local, false, false);
    check(read_text(machine_root / ".vscode/settings.json").find("userSetting") == std::string::npos,
          "Managed settings must be regenerated");

    write(root / "CMakeLists.txt", read_text(root / "CMakeLists.txt") + "# manual edit\n");
    config["standard"] = 17;
    save_project(root, config, Json::object(), false, false);
    check(read_text(root / "CMakeLists.txt").find("# manual edit") == std::string::npos, "Managed edits must be overwritten");
    check(read_text(source) == user_code, "Conflict damaged source");
    check(!fs::exists(root / ".cmint/lock"), "Lock leaked after conflict");

    const auto state = Json::parse(old_state);
    write(root / "CMakeLists.txt", state["files"]["CMakeLists.txt"]);
    config["vcpkg"] = true;
    write(root / "vcpkg.json", "{}\n");
    rejects([&] { save_project(root, config, Json::object(), false, false); }, "unowned");
    fs::remove(root / "vcpkg.json");
    auto corrupt = state;
    corrupt["files"]["../escape.txt"] = "bad";
    write(root / ".cmint/state.json", json_text(corrupt));
    rejects([&] { save_project(root, config, Json::object(), false, false); }, "Unsafe managed path");
    write(root / ".cmint/state.json", old_state);
    fs::remove(root / "CMakeLists.txt");
    save_project(root, config, Json::object(), false, false);
    check(fs::exists(root / "CMakeLists.txt"), "Missing managed configuration must be regenerated");
}

void structure(const fs::path& root) {
    auto c = default_config("demo");
    c.erase("headerExtension");
    c.erase("sourceExtension");
    c["tests"] = true;
    initialize_structure(c);
    save_project(root, c, Json::object(), true, false);
    auto command = [&](const std::string& action, const std::string& kind,
                       const std::string& name, const Json& options = Json::object(), bool preview = false) {
        structure_command(root, action, kind, name, options, true, preview);
    };
    const auto original = read_text(root / "src/demo_core.cpp");
    command("edit", "file", "src/demo_core.cpp", {{"name", "src/greeting.cpp"}}, true);
    check(read_text(root / "src/demo_core.cpp") == original && !fs::exists(root / "src/greeting.cpp"),
          "Rename dry run must not move business files");
    command("edit", "file", "src/demo_core.cpp", {{"name", "src/greeting.cpp"}});
    command("edit", "file", "include/demo/demo_core.hpp", {{"name", "include/demo/greeting.hpp"}});
    command("edit", "file", "src/internal/message.hpp", {{"name", "src/internal/text.hpp"}});
    check(read_text(root / "src/greeting.cpp").find("#include <demo/greeting.hpp>") != std::string::npos &&
          read_text(root / "src/greeting.cpp").find("text.hpp") != std::string::npos, "Rename must rewrite resolved includes");
    check(read_text(root / "tests/smoke.cpp").find("<demo/greeting.hpp>") != std::string::npos, "Smoke includes updated");
    c = project_config(root);
    save_project(root, c, Json::object(), false, false);
    check(!fs::exists(root / "src/demo_core.cpp") && !fs::exists(root / "include/demo/demo_core.hpp"),
          "Renamed seed files must not be recreated");
    command("add", "target", "net", {{"type", "SHARED"}});
    command("add", "kit", "http", {{"target", "net"}, {"visibility", "public"}});
    check(read_text(root / "libraries/net/src/http/http_kit.cpp").find("<demo/net/http/http_kit.hpp>") != std::string::npos,
          "Ordinary kits need a registered implementation including their header");
    command("add", "kit", "generic", {{"target", "demo"}, {"template", true}});
    check(fs::exists(root / "apps/demo/src/generic/generic_kit.hpp") &&
          !fs::exists(root / "apps/demo/src/generic/generic_kit.cpp"), "Template kit must remain header-only");
    rejects([&] { command("edit", "kit", "generic", {{"visibility", "public"}}); }, "must be internal");
    command("remove", "kit", "generic");
    command("add", "class", "Request", {{"kit", "http"}});
    command("add", "class", "Cache", {{"kit", "http"}, {"template", true}});
    command("add", "kit", "storage", {{"target", "net"}, {"visibility", "internal"}});
    command("add", "class", "Store", {{"kit", "storage"}});
    command("edit", "kit", "storage", {{"visibility", "public"}});
    check(read_text(root / "libraries/net/src/storage/storage_kit.cpp").find("<demo/net/storage/storage_kit.hpp>") != std::string::npos,
          "Changing kit visibility must update its implementation include");
    check(read_text(root / "libraries/net/include/demo/net/storage/store.hpp").find("class DEMO_NET_EXPORT Store") != std::string::npos,
          "Promoting a kit must export ordinary library classes");
    command("edit", "kit", "storage", {{"visibility", "internal"}});
    check(read_text(root / "libraries/net/src/internal/storage/store.hpp").find("class DEMO_NET_EXPORT Store") == std::string::npos,
          "Demoting a kit must remove its class exports");
    command("edit", "kit", "http", {{"depends", "storage"}});
    rejects([&] { command("edit", "kit", "storage", {{"depends", "http"}}); }, "cycle");
    command("add", "kit", "client", {{"target", "demo"}, {"depends", "http"}});
    rejects([&] { command("edit", "kit", "client", {{"depends", "storage"}}); }, "Internal kit");
    rejects([&] { command("remove", "kit", "http"); }, "still depended on by kit");
    command("remove", "kit", "client");
    const auto header = root / "libraries/net/include/demo/net/http/cache.hpp";
    check(read_text(header).find("template <typename T>") != std::string::npos &&
          read_text(header).find("#ifndef CMINT_") != std::string::npos &&
          read_text(header).find("Generated by cmint (user-owned source file)") != std::string::npos &&
          read_text(header).find("/**") == 0 &&
          !fs::exists(root / "libraries/net/src/http/cache.cpp"), "Template uses a guarded header with block banner");
    {
        auto pragma_cfg = default_config("pragma-demo");
        pragma_cfg["headerGuard"] = "pragma";
        initialize_structure(pragma_cfg);
        validate_config(pragma_cfg);
        const auto pragma_seeds = render_seeds(pragma_cfg);
        const auto& lib_h = pragma_seeds.at("include/pragma_demo/pragma_demo_core.hxx");
        check(lib_h.find("#pragma once\n") != std::string::npos &&
              lib_h.find("#ifndef CMINT_") == std::string::npos &&
              lib_h.find("/**") == 0, "headerGuard=pragma generates #pragma once headers with block banner");
        const auto& seed_readme = pragma_seeds.at("README.md");
        check(seed_readme.find("cmint deps add fmt") != std::string::npos &&
              seed_readme.find("cmint deps add . ") == std::string::npos &&
              seed_readme.find("#pragma once") != std::string::npos &&
              pragma_seeds.at(".gitignore").find("/dist/\n") != std::string::npos,
              "Generated README and .gitignore reflect current CLI commands and install artifacts");
        auto bad_guard = default_config("bad-guard");
        bad_guard["headerGuard"] = "invalid";
        rejects([&] { validate_config(bad_guard); }, "Unsupported headerGuard");
    }
    const auto request = root / "libraries/net/src/http/request.cpp";
    write(request, read_text(request) + "\n// Request stays in comments\n"
        "const char* description = \"Request\";\nconst char* raw = R\"tag(Request)tag\";\n"
        "const auto unicode_raw = u8R\"tag(Request)tag\";\nconstexpr auto count = 1'000;\n");
    command("edit", "class", "Request", {{"name", "HttpRequest"}});
    const auto renamed = read_text(root / "libraries/net/src/http/http_request.cpp");
    check(renamed.find("HttpRequest::HttpRequest()") != std::string::npos &&
          renamed.find("// Request stays") != std::string::npos &&
          renamed.find("u8R\"tag(Request)tag\"") != std::string::npos &&
          renamed.find("1'000") != std::string::npos, "Class rename must preserve comments and literals");
    command("edit", "kit", "http", {{"name", "transport"}, {"namespace", "demo::net::transport"}});
    check(fs::exists(root / "libraries/net/include/demo/net/transport/http_request.hpp") &&
          fs::exists(root / "libraries/net/include/demo/net/transport/transport_kit.hpp") &&
          !fs::exists(root / "libraries/net/include/demo/net/transport/http_kit.hpp") &&
          !fs::exists(root / "libraries/net/src/http/http_request.cpp") &&
          !fs::exists(root / "libraries/net/src/transport/http_kit.cpp"), "Kit rename moves owned files and renames kit entry files");
    check(read_text(root / "libraries/net/src/transport/http_request.cpp").find("namespace demo::net::transport") != std::string::npos,
          "Kit namespace rename updates business code");
    const auto renamed_kit_src = read_text(root / "libraries/net/src/transport/transport_kit.cpp");
    check(renamed_kit_src.find("namespace demo::net::transport") != std::string::npos &&
          renamed_kit_src.find("#include <demo/net/transport/transport_kit.hpp>") != std::string::npos,
          "Kit rename must move and rewrite its implementation and include");
    check(read_text(root / "libraries/net/include/demo/net/transport/transport_kit.hpp")
              .find("CMINT_LIBRARIES_NET_INCLUDE_DEMO_NET_TRANSPORT_TRANSPORT_KIT_HPP_INCLUDED") != std::string::npos,
          "Kit rename must update kit header include guard");
    command("edit", "target", "demo", {{"links", "net,demo_core"}});
    rejects([&] { command("remove", "target", "net"); }, "still linked");
    command("edit", "target", "net", {{"links", "demo_core"}});
    const auto state = read_text(root / ".cmint/state.json");
    rejects([&] { command("edit", "target", "demo_core", {{"links", "net"}}); }, "cycle");
    check(read_text(root / ".cmint/state.json") == state, "Invalid dependency edit changed database");
    rejects([&] { command("add", "file", "../outside.cpp", {{"target", "demo_core"}}); }, "Source path");
    rejects([&] { command("edit", "file", "src/greeting.cpp", {{"name", "src/internal/text.hpp"}}); }, "role");
    command("remove", "class", "Cache");
    check(!fs::exists(root / "libraries/net/include/demo/net/transport/cache.hpp"), "Class removal deletes its header");
    command("edit", "target", "demo", {{"links", "demo_core"}});
    command("remove", "target", "net");
    check(!fs::exists(root / "libraries/net/src/transport/http_request.cpp"), "Target removal deletes registered sources");
    c = project_config(root);
    save_project(root, c, Json::object(), false, false);
    check(!fs::exists(root / "libraries/net/include/demo/net/transport/cache.hpp"), "Deleted class must stay deleted");
    write(root / ".cmint/project.json", "manually corrupted");
    check(project_config(root).at("name") == "demo", "Read authoritative registry from snapshot");
    save_project(root, c, Json::object(), false, false);
    check(read_json(root / ".cmint/project.json").at("name") == "demo", "Metadata view regenerated");
    const auto greeting = read_text(root / "src/greeting.cpp");
    write(root / "src/greeting.cpp", greeting + "// concurrent business edit\n");
    rejects([&] {
        save_project(root, c, Json::object(), false, false,
            FileChanges{{"src/greeting.cpp", std::string("stale replacement")}},
            FileChanges{{"src/greeting.cpp", greeting}}, c);
    }, "Source changed during");
    check(read_text(root / "src/greeting.cpp").find("concurrent business edit") != std::string::npos,
          "A stale source operation must not overwrite newly saved business code");
    command("add", "file", "include/demo/only_test.hpp",
            {{"target", "demo_core"}, {"visibility", "public"}});
    const auto smoke = read_text(root / "tests/smoke.cpp");
    write(root / "tests/smoke.cpp", "#include <demo/only_test.hpp>\n" + smoke);
    const auto before_removal = read_text(root / ".cmint/state.json");
    rejects([&] { command("remove", "file", "include/demo/only_test.hpp"); },
            "Source still includes a file being removed: tests/smoke.cpp:1 (#include <demo/only_test.hpp> -> include/demo/only_test.hpp)");
    check(fs::exists(root / "include/demo/only_test.hpp") &&
          read_text(root / ".cmint/state.json") == before_removal,
          "Rejected test-header removal must preserve both source and registry");
    // Multi-file references (including Windows CRLF line endings) list all referencing files and suggest --force.
    const auto greeting_before = read_text(root / "src/greeting.cpp");
    write(root / "src/greeting.cpp", "#include <demo/only_test.hpp>\r\n" + greeting_before);
    rejects([&] { command("remove", "file", "include/demo/only_test.hpp"); },
            "src/greeting.cpp:1");
    rejects([&] { command("remove", "file", "include/demo/only_test.hpp"); },
            "--force");
    command("remove", "file", "include/demo/only_test.hpp", {{"force", true}});
    check(!fs::exists(root / "include/demo/only_test.hpp"),
          "Force removal must delete the file even when other sources still include it");
    check(read_text(root / "tests/smoke.cpp").find("#include <demo/only_test.hpp>") != std::string::npos,
          "Force removal must leave user-owned referencing sources untouched");
    write(root / "src/greeting.cpp", greeting_before);
    write(root / "tests/smoke.cpp", smoke);
}

void compile_database(const fs::path& root) {
    fs::create_directories(root / "build/local");
    const auto source = root / "build/local/compile_commands.json";
    const auto destination = root / "compile_commands.json";
    const Json entry{{"directory", root.generic_string()}, {"file", "main.cpp"},
                     {"command", "c++ -c main.cpp"}};
    write(source, json_text(Json::array({entry})));
    sync_compile_commands(root);
    const auto good = read_text(destination);
    for (const auto& invalid : std::vector<Json>{
             Json::array(), Json::object(), Json::array({Json::object()}),
             Json::array({{{"directory", "."}, {"file", "main.cpp"}, {"arguments", {17}}}}),
             Json::array({{{"directory", "."}, {"file", "main.cpp"}, {"command", ""}}})}) {
        write(source, json_text(invalid));
        rejects([&] { sync_compile_commands(root); }, "invalid compile database");
        check(read_text(destination) == good, "Invalid database must not replace the usable editor database");
    }
    auto arguments = entry;
    arguments.erase("command");
    arguments["arguments"] = {"c++", "-c", "main.cpp", "-DVALUE="};
    write(source, json_text(Json::array({arguments})));
    sync_compile_commands(root);
    check(read_json(destination).at(0).at("arguments") == arguments.at("arguments"),
          "Argument-array compilation databases must remain supported");
}

void managed_tests(const fs::path &root) {
    auto c = default_config("demo");
    save_project(root, c, Json::object(), true, false);
    auto command = [&](const std::string &action, const std::string &entity, const std::string &name,
                       const Json &options = Json::object(), bool preview = false) {
        structure_command(root, action, entity, name, options, true, preview);
    };
    const auto original = read_text(root / ".cmint/state.json");
    command("add", "test", "core-check", {{"target", "demo_core"}}, true);
    check(read_text(root / ".cmint/state.json") == original && !fs::exists(root / "tests"),
          "Test preview must not modify the project");
    command("add", "test", "core-check", {{"target", "demo_core"}});
    command("add", "test", "app-check", {{"target", "demo"}});
    c = project_config(root);
    check(c.at("apps") == Json::array({"demo"}) && c.at("testCases").size() == 2 && c.at("tests") == true,
          "Tests must not become application targets or create extra smoke tests");
    command("add", "kit", "fixtures", {{"target", "core-check"}});
    command("add", "file", "helper.cxx", {{"target", "core-check"}});
    const auto business = std::string("#include \"fixtures/fixtures_kit.hxx\"\nint main() { return 0; }\n");
    write(root / "tests/core-check/src/core_check_test.cxx", business);
    command("edit", "file", "tests/core-check/src/core_check_test.cxx", {{"name", "checks.cxx"}});
    command("edit", "test", "core-check",
            {{"name", "renamed"},
             {"enabled", "false"},
             {"args", "[\"hello world\", \"${literal}\", \"a;b\"]"},
             {"timeout", "45"}});
    check(read_text(root / "tests/renamed/src/checks.cxx") == business &&
              !fs::exists(root / "tests/core-check/src/checks.cxx") &&
              fs::exists(root / "tests/renamed/src/fixtures/fixtures_kit.hxx"),
          "Test rename must move owned files/kits and preserve business contents");
    c = project_config(root);
    const auto generated = render_shared(c);
    check(generated.at(".cmint/cmake/Tests.cmake").find("TIMEOUT 45 DISABLED TRUE") != std::string::npos &&
              generated.at(".cmint/cmake/targets/renamed.cmake").find("install(") == std::string::npos,
          "Test properties must be generated and test runners must not be installed");
    const auto before = read_text(root / ".cmint/state.json");
    rejects([&] { command("add", "test", "app-check", {{"target", "demo"}}); }, "duplicate test");
    rejects([&] { command("edit", "test", "renamed", {{"timeout", "0"}}); }, "timeout");
    rejects([&] { command("edit", "test", "renamed", {{"args", "[17]"}}); }, "string array");
    rejects([&] { command("edit", "test", "renamed", {{"args", "[\"$<CONFIG>\"]"}}); },
            "generator expressions");
    rejects([&] { command("edit", "test", "app-check", {{"target", "demo_core"}}); }, "Invalid selection");
    rejects([&] { command("edit", "test", "renamed", {{"links", "-"}}); }, "must link");
    rejects([&] { command("remove", "target", "demo"); }, "still has test");
    rejects([&] { command("remove", "target", "renamed"); }, "manage a test runner");
    check(read_text(root / ".cmint/state.json") == before, "Rejected test edits must be atomic");
    command("edit", "target", "demo", {{"name", "client"}});
    check(project_config(root).at("testCases").at(1).at("target") == "client",
          "Target renames must update command tests");
    command("add", "target", "other");
    command("add", "kit", "shared-fixtures", {{"target", "demo_core"}, {"visibility", "public"}});
    command("edit", "kit", "fixtures", {{"depends", "shared-fixtures"}});
    command("edit", "test", "renamed", {{"target", "other"}, {"links", "other,demo_core"}});
    c = project_config(root);
    c["tests"] = false;
    save_project(root, c, Json::object(), false, false);
    check(fs::exists(root / "tests/renamed/src/checks.cxx") &&
              !fs::exists(root / ".cmint/cmake/Tests.cmake"),
          "Disabling tests must preserve their sources");
    rejects([&] { command("remove", "target", "other"); }, "still has test");
    command("remove", "test", "renamed");
    command("remove", "test", "app-check");
    c = project_config(root);
    c["tests"] = true;
    save_project(root, c, Json::object(), false, false);
    check(c.at("testCases").empty() && !fs::exists(root / "tests/renamed/src/checks.cxx") &&
              !fs::exists(root / "tests/smoke.cxx"),
          "Deleted tests must not be seeded again");

    // Load a pre-registry schema-2 snapshot without moving or replacing its smoke source.
    const auto legacy = root / "legacy";
    c = default_config("legacy");
    c["tests"] = true;
    save_project(legacy, c, Json::object(), true, false);
    auto state = read_json(legacy / ".cmint/state.json");
    auto metadata = Json::parse(state.at("files").at(".cmint/project.json").get<std::string>());
    metadata.erase("testCases");
    metadata["targets"].erase(metadata["targets"].end() - 1);
    metadata["files"].erase(metadata["files"].end() - 1);
    state["files"][".cmint/project.json"] = json_text(metadata);
    write(legacy / ".cmint/state.json", json_text(state));
    const auto smoke = read_text(legacy / "tests/smoke.cxx") + "// keep custom check\n";
    write(legacy / "tests/smoke.cxx", smoke);
    c = project_config(legacy);
    check(c.at("testCases").at(0).at("runner") == "legacy_tests",
          "Legacy smoke must enter the test registry");
    save_project(legacy, c, Json::object(), false, false);
    check(read_text(legacy / "tests/smoke.cxx") == smoke, "Migration must preserve test content");
    structure_command(legacy, "edit", "file", "tests/smoke.cxx", {{"name", "checks.cxx"}}, true, false);
    structure_command(legacy, "edit", "test", "smoke", {{"name", "legacy-check"}}, true, false);
    check(read_text(legacy / "tests/legacy-check/src/checks.cxx") == smoke &&
              !fs::exists(legacy / "tests/smoke.cxx"),
          "Legacy smoke rename must not recreate its old file");
}

void ergonomics_and_toolchain(const fs::path& root) {
    // 1. Toolchain discovery must exclude compiler cache wrappers (ccache/sccache).
    for (const auto& tool : discover_toolchains()) {
        auto lower = tool.compiler;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        check(lower.find("ccache") == std::string::npos && lower.find("sccache") == std::string::npos,
              "Compiler discovery must not pick a cache wrapper: " + tool.compiler);
    }

    // 2. Local preset launcher validation.
    auto cfg = default_config("ergo");
    Json local{{"host", "Linux"}, {"family", "gcc"}, {"compiler", "/usr/bin/g++"},
               {"architecture", "x64"}, {"ninja", "/usr/bin/ninja"}, {"environment", Json::object()},
               {"vcpkgRoot", ""}, {"triplet", ""}, {"buildType", "Debug"},
               {"sanitizer", "none"}, {"lto", false}, {"launcher", "bogus-launcher"}};
    rejects([&] { render_local(cfg, local); }, "Unsupported compiler launcher");
    local["launcher"] = "off";
    const auto off_presets = Json::parse(render_local(cfg, local).at("CMakeUserPresets.json"));
    check(!off_presets["configurePresets"][0]["cacheVariables"].contains("CMAKE_CXX_COMPILER_LAUNCHER"),
          "Disabled launcher must not emit CMAKE_CXX_COMPILER_LAUNCHER");
    const auto local_display = off_presets["configurePresets"][0].at("displayName").get<std::string>();
    check(local_display.find("Linux GCC (x64)") != std::string::npos &&
              local_display.find("[No Sanitizer]") != std::string::npos &&
              off_presets["buildPresets"][0].at("displayName") == local_display &&
              off_presets["testPresets"][0].at("displayName") == local_display,
          "Local preset displayName must clearly show platform, compiler, and sanitizer state: " + local_display);
    local["sanitizer"] = "address";
    local["lto"] = true;
    const auto asan_presets = Json::parse(render_local(cfg, local).at("CMakeUserPresets.json"));
    check(asan_presets["configurePresets"][0].at("displayName").get<std::string>().find("[ASan + UBSan, LTO]") != std::string::npos,
          "Local ASan+LTO displayName mismatch");
    const auto shared_presets = Json::parse(render_shared(cfg).at("CMakePresets.json"));
    bool saw_no_san = false, saw_asan = false, saw_tsan = false;
    for (const auto& p : shared_presets.at("configurePresets")) {
        if (p.value("hidden", false)) continue;
        const auto disp = p.at("displayName").get<std::string>();
        if (disp.find("[No Sanitizer]") != std::string::npos) saw_no_san = true;
        if (disp.find("[ASan + UBSan]") != std::string::npos) saw_asan = true;
        if (disp.find("[TSan]") != std::string::npos) saw_tsan = true;
    }
    check(saw_no_san && saw_asan && saw_tsan, "Shared presets must clearly distinguish No Sanitizer, ASan + UBSan, and TSan");

    // 3. Upward project root discovery from nested directories and source files.
    save_project(root, cfg, Json::object(), true, false);
    const auto nested = root / "apps/ergo/src";
    check(resolve_project_root(nested) == root, "Must resolve project root from nested subdirectory");
    check(resolve_project_root(nested / "main.cxx") == root, "Must resolve project root from source file");
    const auto broken_child = root / "broken-child";
    fs::create_directories(broken_child / ".cmint");
    check(resolve_project_root(broken_child) == broken_child,
          "Broken .cmint directory must not silently walk up to a parent project");
    fs::remove_all(broken_child);

    // 4. clean_project (dry-run, default clean, --all clean, idempotent).
    fs::create_directories(root / "build/local");
    fs::create_directories(root / "vcpkg_installed/arm64-osx");
    write(root / "build/local/artifact.o", "obj");
    write(root / "compile_commands.json", "[]");
    write(root / "vcpkg_installed/arm64-osx/marker.txt", "pkg");
    clean_project(nested, false, true);
    check(fs::exists(root / "build/local/artifact.o") && fs::exists(root / "compile_commands.json"),
          "clean --dry-run must not delete files");
    clean_project(nested, false, false);
    check(!fs::exists(root / "build") && !fs::exists(root / "compile_commands.json") &&
              fs::exists(root / "vcpkg_installed/arm64-osx/marker.txt"),
          "Default clean must remove build/ and compile_commands.json while preserving vcpkg_installed/");
    clean_project(nested, true, false);
    check(!fs::exists(root / "vcpkg_installed"), "clean --all must remove vcpkg_installed/");
    clean_project(root, true, false);

    // 5. INTERFACE target, target defines, platform systemLibs, warningsAsErrors, and injection guards.
    structure_command(root, "add", "target", "hdrkit",
                      {{"type", "INTERFACE"}, {"defines", "HDR_ENABLED=1"},
                       {"systemLibs", "win:ws2_32,linux:pthread,framework:Foundation"}}, true, false);
    const auto hdr_cmake = read_text(root / ".cmint/cmake/targets/hdrkit.cmake");
    check(hdr_cmake.find("add_library(hdrkit INTERFACE)") != std::string::npos &&
              hdr_cmake.find("target_compile_definitions(hdrkit INTERFACE \"HDR_ENABLED=1\")") != std::string::npos &&
              hdr_cmake.find("if(WIN32)") != std::string::npos &&
              hdr_cmake.find("if(UNIX AND NOT APPLE)") != std::string::npos &&
              hdr_cmake.find("-framework Foundation") != std::string::npos &&
              hdr_cmake.find("generate_export_header") == std::string::npos,
          "INTERFACE target CMake generation mismatch:\n" + hdr_cmake);
    structure_command(root, "edit", "target", "ergo_core",
                      {{"defines", "CORE_FLAG=7"}, {"scope", "PUBLIC"},
                       {"warningsAsErrors", "true"}}, true, false);
    const auto core_cmake = read_text(root / ".cmint/cmake/targets/ergo_core.cmake");
    check(core_cmake.find("target_compile_definitions(ergo_core PUBLIC \"CORE_FLAG=7\")") != std::string::npos &&
              core_cmake.find("-Werror") != std::string::npos &&
              core_cmake.find("/WX") != std::string::npos,
          "Target defines or warnings-as-errors missing:\n" + core_cmake);
    auto bad_cfg = project_config(root);
    bad_cfg["targets"][0]["defines"] = Json::array({"BAD);file(REMOVE"});
    rejects([&] { validate_config(bad_cfg); }, "Invalid target define");
    bad_cfg = project_config(root);
    bad_cfg["targets"][0]["systemLibs"] = Json::array({"bad;rm"});
    rejects([&] { validate_config(bad_cfg); }, "Invalid or duplicate system library");

    // 5b. Template files (.tpp/.inl), persistent template kits, split templates, class conversion,
    // conditional/string defines, version header generation, and header guard migration.
    check(source_guard("include/ergo/ergo_core.hxx") == "CMINT_INCLUDE_ERGO_ERGO_CORE_HXX_INCLUDED",
          "source_guard should produce readable include guard names");
    check(fs::exists(root / ".cmint/cmake/templates/ergo_core_version.hxx.in") &&
              fs::exists(root / ".cmint/cmake/templates/hdrkit_version.hxx.in"),
          "Library targets (STATIC/SHARED/INTERFACE) must generate version header templates");
    const auto hdrkit_cmake = read_text(root / ".cmint/cmake/targets/hdrkit.cmake");
    check(hdrkit_cmake.find("configure_file") != std::string::npos &&
              hdrkit_cmake.find("ergo/hdrkit/version.hxx") != std::string::npos &&
              hdrkit_cmake.find("PROJECT_BINARY_DIR}/include") != std::string::npos,
          "INTERFACE target cmake must configure and expose generated version header:\n" + hdrkit_cmake);

    // .tpp / .inl files allowed in INTERFACE targets and tracked normally.
    structure_command(root, "add", "file", "detail.inl", {{"target", "hdrkit"}, {"kit", "-"}}, true, false);
    check(fs::exists(root / "libraries/hdrkit/include/ergo/hdrkit/detail.inl"),
          ".inl header-like file should be supported in INTERFACE targets");

    // Persistent template kit: classes added to it default to template=true.
    structure_command(root, "add", "kit", "algos",
                      {{"target", "ergo_core"}, {"visibility", "public"}, {"template", true}}, true, false);
    structure_command(root, "add", "class", "RingBuffer",
                      {{"kit", "algos"}, {"templateParams", "typename T, std::size_t N"}, {"splitTemplate", true}},
                      true, false);
    check(fs::exists(root / "include/ergo/algos/ring_buffer.hxx") &&
              fs::exists(root / "include/ergo/algos/ring_buffer.tpp") &&
              !fs::exists(root / "src/algos/ring_buffer.cxx"),
          "Template kit must default classes to template and support split .tpp");
    const auto rb_h = read_text(root / "include/ergo/algos/ring_buffer.hxx");
    const auto rb_tpp = read_text(root / "include/ergo/algos/ring_buffer.tpp");
    check(rb_h.find("template <typename T, std::size_t N>") != std::string::npos &&
              rb_h.find("#include \"ring_buffer.tpp\"") != std::string::npos &&
              rb_tpp.find("RingBuffer<T, N>::RingBuffer() = default;") != std::string::npos,
          "Split template class content mismatch:\n" + rb_h + "\n---\n" + rb_tpp);

    // Renaming split template class renames both .hxx and .tpp and rewrites #include.
    structure_command(root, "edit", "class", "RingBuffer", {{"name", "CircularQueue"}}, true, false);
    check(fs::exists(root / "include/ergo/algos/circular_queue.hxx") &&
              fs::exists(root / "include/ergo/algos/circular_queue.tpp") &&
              read_text(root / "include/ergo/algos/circular_queue.hxx").find("circular_queue.tpp") != std::string::npos,
          "Renaming split template class must rename .tpp and rewrite #include");

    // Convert template class -> non-template -> template.
    structure_command(root, "edit", "class", "CircularQueue", {{"template", false}}, true, false);
    check(!fs::exists(root / "include/ergo/algos/circular_queue.tpp") &&
              fs::exists(root / "src/algos/circular_queue.cxx") &&
              read_text(root / "include/ergo/algos/circular_queue.hxx").find("ERGO_EXPORT CircularQueue") != std::string::npos,
          "Template -> non-template class conversion failed");
    structure_command(root, "edit", "class", "CircularQueue",
                      {{"template", true}, {"templateParams", "typename Item"}}, true, false);
    check(!fs::exists(root / "src/algos/circular_queue.cxx") &&
              read_text(root / "include/ergo/algos/circular_queue.hxx").find("template <typename Item>") != std::string::npos,
          "Non-template -> template class conversion failed");

    // Conditional macros, string literal macros, per-define scope prefix, and --define-scope.
    structure_command(root, "edit", "target", "ergo_core",
                      {{"addDefine", "win:NOMINMAX,debug:ENABLE_ASSERTS=1,PUBLIC:APP_CHANNEL=\"dev\""}}, true, false);
    structure_command(root, "edit", "target", "ergo_core",
                      {{"defineScope", "debug:ENABLE_ASSERTS=PUBLIC"}}, true, false);
    const auto updated_core_cmake = read_text(root / ".cmint/cmake/targets/ergo_core.cmake");
    check(updated_core_cmake.find("if(WIN32)\n    target_compile_definitions(ergo_core PRIVATE \"NOMINMAX\")\nendif()") != std::string::npos &&
              updated_core_cmake.find("target_compile_definitions(ergo_core PUBLIC \"$<$<CONFIG:Debug>:ENABLE_ASSERTS=1>\")") != std::string::npos &&
              updated_core_cmake.find("target_compile_definitions(ergo_core PUBLIC \"APP_CHANNEL=\\\"dev\\\"\")") != std::string::npos,
          "Conditional/string/per-scope defines CMake mismatch:\n" + updated_core_cmake);

    // Header guard migration (guard -> pragma -> guard).
    auto mig_cfg = project_config(root);
    mig_cfg["headerGuard"] = "pragma";
    auto [to_pragma_changes, to_pragma_exp] = plan_header_guard_migration(root, mig_cfg);
    check(!to_pragma_changes.empty(), "Expected tracked headers to migrate to #pragma once");
    save_project(root, mig_cfg, local_config(root), false, false, to_pragma_changes, to_pragma_exp, project_config(root));
    check(read_text(root / "include/ergo/ergo_core.hxx").find("#pragma once") != std::string::npos &&
              read_text(root / "include/ergo/ergo_core.hxx").find("#ifndef ") == std::string::npos,
          "Migration to #pragma once did not convert tracked header");
    mig_cfg["headerGuard"] = "guard";
    auto [to_guard_changes, to_guard_exp] = plan_header_guard_migration(root, mig_cfg);
    save_project(root, mig_cfg, local_config(root), false, false, to_guard_changes, to_guard_exp, project_config(root));
    check(read_text(root / "include/ergo/ergo_core.hxx").find("#ifndef CMINT_INCLUDE_ERGO_ERGO_CORE_HXX_INCLUDED") != std::string::npos &&
              read_text(root / "include/ergo/ergo_core.hxx").find("#pragma once") == std::string::npos,
          "Migration back to include guards did not restore readable guard");

    // 5c. Local/prebuilt vendor management (SHARED/STATIC/INTERFACE/CMAKE, --copy, runtime copy, eject).
    const auto ext_sdk = root.parent_path() / "colleague-sdk";
    fs::create_directories(ext_sdk / "include");
    fs::create_directories(ext_sdk / "lib");
    fs::create_directories(ext_sdk / "bin");
    fs::create_directories(ext_sdk / "sub");
    write(ext_sdk / "include/foo.hpp", "#pragma once\nint foo_val();\n");
    write(ext_sdk / "lib/foo.lib", "stub-implib\n");
    write(ext_sdk / "bin/foo.dll", "stub-dll\n");
    write(ext_sdk / "sub/CMakeLists.txt", "add_library(sub_lib INTERFACE)\nadd_library(sub::lib ALIAS sub_lib)\n");
    vendor_command(root, "add", "foo", {
        {"type", "SHARED"},
        {"include", (ext_sdk / "include").string()},
        {"lib", "win:" + (ext_sdk / "lib/foo.lib").string()},
        {"dll", "win:" + (ext_sdk / "bin/foo.dll").string()},
        {"defines", "FOO_DLL=1"},
        {"copy", true},
        {"target", "ergo_core"},
        {"scope", "PUBLIC"}
    }, true, false);
    check(fs::exists(root / "third_party/foo/include/foo.hpp") &&
              fs::exists(root / "third_party/foo/lib/win/foo.lib") &&
              fs::exists(root / "third_party/foo/bin/win/foo.dll"),
          "vendor add --copy must organize external artifacts into third_party/<name>/");
    const auto vendors_cmake = read_text(root / ".cmint/cmake/Vendors.cmake");
    check(vendors_cmake.find("add_library(vendor::foo SHARED IMPORTED GLOBAL)") != std::string::npos &&
              vendors_cmake.find("IMPORTED_IMPLIB") != std::string::npos &&
              vendors_cmake.find("IMPORTED_LOCATION") != std::string::npos &&
              vendors_cmake.find("add_custom_command(TARGET ergo POST_BUILD") != std::string::npos &&
              vendors_cmake.find("install(FILES") != std::string::npos,
          "Vendors.cmake missing expected SHARED IMPORTED / POST_BUILD / install rules:\n" + vendors_cmake);
    vendor_command(root, "add", "sub", {
        {"type", "CMAKE"},
        {"cmakeTarget", "sub::lib"},
        {"sourceDir", (ext_sdk / "sub").string()},
        {"copy", true},
        {"target", "ergo"}
    }, true, false);
    const auto vendors_cmake2 = read_text(root / ".cmint/cmake/Vendors.cmake");
    check(vendors_cmake2.find("add_subdirectory(\"${PROJECT_SOURCE_DIR}/third_party/sub\"") != std::string::npos &&
              read_text(root / "CMakeLists.txt").find("include(.cmint/cmake/Vendors.cmake)") != std::string::npos &&
              read_text(root / "CMakeLists.txt").find("cmint_vendor_runtime_setup()") != std::string::npos,
          "CMAKE vendor or root CMakeLists.txt wiring missing:\n" + vendors_cmake2);
    vendor_command(root, "remove", "foo", {{"deleteFiles", true}}, true, false);
    vendor_command(root, "remove", "sub", {{"deleteFiles", true}}, true, false);
    check(!fs::exists(root / "third_party/foo") && !fs::exists(root / "third_party/sub"),
          "vendor remove --delete-files must clean up copied third_party/<name>/ directories");

    // 5d. Target assets, PCH, Unity Build, GUI subsystem, exceptions/rtti, compile/link options,
    // PREFIX vendor, Catch2/GTest test templates, and ci init.
    structure_command(root, "edit", "target", "ergo_core", {
        {"pch", "<vector>,<string>"},
        {"unityBuild", "true"},
        {"exceptions", "false"},
        {"rtti", "false"},
        {"compileOptions", "clang:-Wno-unused-parameter,msvc:/wd4100"},
        {"linkOptions", "unix:-Wl,--as-needed"},
        {"assets", "assets,configs/app.json:configs/app.json"}
    }, true, false);
    structure_command(root, "edit", "target", "ergo", {{"gui", "true"}}, true, false);
    const auto adv_core_cmake = read_text(root / ".cmint/cmake/targets/ergo_core.cmake");
    const auto adv_exe_cmake = read_text(root / ".cmint/cmake/targets/ergo.cmake");
    const auto assets_cmake = read_text(root / ".cmint/cmake/Assets.cmake");
    check(adv_core_cmake.find("target_precompile_headers(ergo_core PRIVATE") != std::string::npos &&
              adv_core_cmake.find("UNITY_BUILD ON") != std::string::npos &&
              adv_core_cmake.find("-fno-exceptions") != std::string::npos &&
              adv_core_cmake.find("-fno-rtti") != std::string::npos &&
              adv_core_cmake.find("-Wno-unused-parameter") != std::string::npos &&
              adv_exe_cmake.find("WIN32_EXECUTABLE ON") != std::string::npos &&
              assets_cmake.find("copy_directory") != std::string::npos &&
              assets_cmake.find("configs/app.json") != std::string::npos,
          "Advanced target options or Assets.cmake mismatch:\n" + adv_core_cmake + "\n---\n" + assets_cmake);
    rejects([&] { structure_command(root, "edit", "target", "ergo_core", {{"gui", "true"}}, true, false); },
            "Only EXECUTABLE targets can enable gui");
    rejects([&] { structure_command(root, "edit", "target", "hdrkit", {{"pch", "<vector>"}}, true, false); },
            "INTERFACE target cannot specify precompiled headers");
    rejects([&] { structure_command(root, "edit", "target", "ergo_core", {{"assets", "../escape"}}, true, false); },
            "project-relative");

    // Catch2 / GTest test framework templates.
    structure_command(root, "add", "test", "catch-demo", {{"target", "ergo_core"}, {"type", "unit"}, {"framework", "catch2"}}, true, false);
    structure_command(root, "add", "test", "gtest-demo", {{"target", "ergo_core"}, {"type", "unit"}, {"framework", "gtest"}}, true, false);
    check(read_text(root / "tests/catch-demo/src/catch_demo_test.cxx").find("catch2/catch_test_macros.hpp") != std::string::npos &&
              read_text(root / "tests/gtest-demo/src/gtest_demo_test.cxx").find("gtest/gtest.h") != std::string::npos,
          "Catch2/GTest test templates not generated");

    // ci init workflow generation.
    ci_init_command(root, {{"platforms", "ubuntu,macos"}, {"formatCheck", true}, {"installCheck", true}}, true, false);
    const auto ci_yml = read_text(root / ".github/workflows/ci.yml");
    check(ci_yml.find("linux-gcc-release") != std::string::npos &&
              ci_yml.find("macos-clang-release") != std::string::npos &&
              ci_yml.find("clang-format --dry-run --Werror") != std::string::npos &&
              ci_yml.find("cmake --install") != std::string::npos,
          "ci init workflow content mismatch:\n" + ci_yml);
    rejects([&] { ci_init_command(root, {}, true, false); }, "Workflow already exists");

    // 6. status --sync detects untracked IDE-created files and missing deleted files.
    const auto ide_file = root / "apps/ergo/src/ide_helper.cxx";
    write(ide_file, "int ide_helper() { return 1; }\n");
    status_command(root, true, true, false, false);
    auto synced = project_config(root);
    check(std::any_of(synced.at("files").begin(), synced.at("files").end(),
                      [](const Json& f) { return f.at("path") == "apps/ergo/src/ide_helper.cxx"; }),
          "status --sync did not register untracked source file");
    fs::remove(ide_file);
    status_command(root, true, true, false, false);
    synced = project_config(root);
    check(std::none_of(synced.at("files").begin(), synced.at("files").end(),
                       [](const Json& f) { return f.at("path") == "apps/ergo/src/ide_helper.cxx"; }),
          "status --sync did not prune missing source file");
}

void path_probing(const fs::path& root) {
    const auto restricted = root / "restricted";
    const auto nonexec = root / "nonexec";
    const auto valid = root / "valid";
    fs::create_directories(restricted);
    fs::create_directories(nonexec);
    fs::create_directories(valid);
    const std::string tool_name = host_os() == "Windows" ? "cmint_probe_tool.exe" : "cmint_probe_tool";
    const auto nonexec_tool = nonexec / tool_name;
    const auto expected_tool = valid / tool_name;
    write(nonexec_tool, "stub\n");
    write(expected_tool, "stub\n");
#ifndef _WIN32
    fs::permissions(nonexec_tool, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
    fs::permissions(expected_tool, fs::perms::owner_all, fs::perm_options::replace);
#endif

    const auto old_path = environment("PATH");
    auto set_path = [](const std::string& value) {
#ifdef _WIN32
        _putenv_s("PATH", value.c_str());
#else
        setenv("PATH", value.c_str(), 1);
#endif
    };
    struct Restore {
        fs::path restricted_dir;
        std::string saved_path;
        std::function<void(const std::string&)> setter;
        ~Restore() {
            std::error_code ec;
            fs::permissions(restricted_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
            setter(saved_path);
        }
    } restore{restricted, old_path, set_path};

#ifndef _WIN32
    std::error_code perm_ec;
    fs::permissions(restricted, fs::perms::none, fs::perm_options::replace, perm_ec);
    set_path(restricted.string() + ":" + nonexec.string() + ":" + valid.string());
#else
    set_path(restricted.string() + ";" + valid.string());
#endif
    const auto found = find_program("cmint_probe_tool");
    check(found == fs::absolute(expected_tool),
          "find_program should skip unreadable/non-executable PATH entries and locate subsequent matches; got: " + found.string());
}

void regression_hardening(const fs::path& root) {
    // 1. Built-in catch2 mapping uses Catch2WithMain.
    const auto catch_map = known_dependency_mapping("catch2");
    check(catch_map.has_value() && catch_map->second == "Catch2::Catch2WithMain",
          "catch2 mapping must default to Catch2::Catch2WithMain");

    // 2. Create a layered project for security & CMake rendering regressions.
    auto cfg = default_config("reg");
    cfg["headerExtension"] = ".hpp";
    cfg["sourceExtension"] = ".cpp";
    cfg["headerGuard"] = "guard";
    cfg["tests"] = true;
    save_project(root, cfg, Json::object(), true, false);

    // PCH injection, malformed compile/link options, and asset mid-path traversal must be rejected.
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"pch", "\" TAG); execute_process(COMMAND id)"}}, true, false);
    }, "Unclosed double quote");
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"pch", "\"bad;pch.hpp\""}}, true, false);
    }, "Invalid or duplicate target pch header");
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"pch", "../outside.hpp"}}, true, false);
    }, "Invalid or duplicate target pch header");
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"compileOptions", "msvc:"}}, true, false);
    }, "Invalid target compileOptions entry");
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"compileOptions", "bogus:-Wall"}}, true, false);
    }, "Invalid target compileOptions entry");
    rejects([&] {
        structure_command(root, "edit", "target", "reg_core",
                          {{"assets", "assets/../../escape"}}, true, false);
    }, "project-relative");

    // Verify -Wl,--as-needed stays intact, '$' and '>' in defines are escaped, none:FOO selector works,
    // Assets.cmake emits RENAME when destination filename differs, and Tests.cmake handles trailing ']='.
    structure_command(root, "edit", "target", "reg_core", {
        {"linkOptions", "unix:-Wl,--as-needed"},
        {"defines", "PRICE=\"$100\",debug:CMP_EXPR=\"a>b\",FOO=1,debug:FOO=2"},
        {"assets", "configs/app.json:etc/runtime.json"}
    }, true, false);
    structure_command(root, "edit", "target", "reg_core", {
        {"defineScope", "none:FOO=PUBLIC"}
    }, true, false);
    const auto reg_core_cmake = read_text(root / ".cmint/cmake/targets/reg_core.cmake");
    const auto reg_assets_cmake = read_text(root / ".cmint/cmake/Assets.cmake");
    check(reg_core_cmake.find("\"-Wl,--as-needed\"") != std::string::npos &&
              reg_core_cmake.find("\\$100") != std::string::npos &&
              reg_core_cmake.find("$<ANGLE-R>") != std::string::npos &&
              reg_core_cmake.find("PUBLIC \"FOO=1\"") != std::string::npos &&
              reg_core_cmake.find("PRIVATE \"$<$<CONFIG:Debug>:FOO=2>\"") != std::string::npos &&
              reg_assets_cmake.find("RENAME \"runtime.json\"") != std::string::npos,
          "CMake escaping / linkOptions / none:FOO / asset RENAME mismatch:\n" + reg_core_cmake + "\n---\n" + reg_assets_cmake);
    structure_command(root, "edit", "target", "reg_core", {{"removeDefine", "none:FOO"}}, true, false);
    check(read_text(root / ".cmint/cmake/targets/reg_core.cmake").find("FOO=2") != std::string::npos &&
              read_text(root / ".cmint/cmake/targets/reg_core.cmake").find("\"FOO=1\"") == std::string::npos,
          "--remove-define none:FOO should keep conditioned debug:FOO");

    structure_command(root, "edit", "test", "smoke", {{"args", "[\"val]=\"]"}}, true, false);
    const auto tests_cmake = read_text(root / ".cmint/cmake/Tests.cmake");
    check(tests_cmake.find("[==[\nval]=]==]") != std::string::npos,
          "Tests.cmake bracket argument must escape trailing ']=':\n" + tests_cmake);

    // 3. Header guard migration: must NOT corrupt value-bearing #ifndef/#define or non-enclosing #ifndef,
    // and must preserve CRLF on legitimate traditional guards.
    structure_command(root, "add", "file", "val_macro.hpp", {{"target", "reg_core"}, {"visibility", "internal"}}, true, false);
    structure_command(root, "add", "file", "split_pp.hpp", {{"target", "reg_core"}, {"visibility", "internal"}}, true, false);
    structure_command(root, "add", "file", "crlf_guard.hpp", {{"target", "reg_core"}, {"visibility", "internal"}}, true, false);
    const std::string val_macro_src = "#ifndef CUSTOM_BUF_SIZE\n#define CUSTOM_BUF_SIZE 64\nint buf_fn();\n#endif\n";
    const std::string split_pp_src = "#ifndef PART_ONE\n#define PART_ONE\nint p1();\n#endif\nint middle();\n#ifdef PART_TWO\nint p2();\n#endif\n";
    const std::string crlf_guard_src = "#ifndef CRLF_G_H\r\n#define CRLF_G_H\r\n\r\nint crlf_ok();\r\n\r\n#endif\r\n";
    write(root / "src/internal/val_macro.hpp", val_macro_src);
    write(root / "src/internal/split_pp.hpp", split_pp_src);
    write(root / "src/internal/crlf_guard.hpp", crlf_guard_src);
    auto migrate_cfg = project_config(root);
    migrate_cfg["headerGuard"] = "pragma";
    const auto [mig_changes, mig_expected] = plan_header_guard_migration(root, migrate_cfg);
    check(!mig_changes.contains("src/internal/val_macro.hpp"),
          "plan_header_guard_migration must not strip value-bearing #define macros");
    check(!mig_changes.contains("src/internal/split_pp.hpp"),
          "plan_header_guard_migration must not strip non-enclosing #ifndef blocks");
    check(mig_changes.contains("src/internal/crlf_guard.hpp") &&
              mig_changes.at("src/internal/crlf_guard.hpp").value() == "#pragma once\r\n\r\nint crlf_ok();\r\n",
          "plan_header_guard_migration should convert enclosing CRLF guard while preserving CRLF");

    // 4. Split template class with default parameter strips default in .tpp, supports editing templateParams,
    // and simultaneous --no-template + --name updates #include and inserts export macro inside guard.
    structure_command(root, "add", "class", "KvStore", {
        {"target", "reg_core"}, {"visibility", "public"},
        {"template", true}, {"splitTemplate", true},
        {"templateParams", "typename K, typename V = int"}
    }, true, false);
    const auto kv_hpp = read_text(root / "include/reg/kv_store.hpp");
    const auto kv_tpp = read_text(root / "include/reg/kv_store.tpp");
    check(kv_hpp.find("template <typename K, typename V = int>") != std::string::npos &&
              kv_tpp.find("template <typename K, typename V>\nKvStore<K, V>::KvStore()") != std::string::npos,
          ".tpp out-of-line definition must omit default template arguments:\n" + kv_tpp);
    structure_command(root, "edit", "class", "KvStore", {
        {"templateParams", "typename A, typename B"}
    }, true, false);
    check(read_text(root / "include/reg/kv_store.hpp").find("template <typename A, typename B>") != std::string::npos &&
              read_text(root / "include/reg/kv_store.tpp").find("KvStore<A, B>::KvStore()") != std::string::npos,
          "Editing templateParams on existing split-template class failed");
    structure_command(root, "edit", "class", "KvStore", {
        {"template", false}, {"name", "PlainStore"}
    }, true, false);
    const auto plain_hpp = read_text(root / "include/reg/plain_store.hpp");
    const auto plain_cpp = read_text(root / "src/plain_store.cpp");
    const auto guard_def_pos = plain_hpp.find("#define CMINT_INCLUDE_REG_PLAIN_STORE_HPP_INCLUDED");
    const auto exp_inc_pos = plain_hpp.find("#include <reg/export.hpp>");
    check(guard_def_pos != std::string::npos && exp_inc_pos != std::string::npos &&
              exp_inc_pos > guard_def_pos &&
              plain_cpp.find("#include <reg/plain_store.hpp>") != std::string::npos &&
              plain_cpp.find("PlainStore::PlainStore()") != std::string::npos,
          "Simultaneous template->non-template + rename failed:\n" + plain_hpp + "\n---\n" + plain_cpp);

    // 5. Cross-target namespace rename protects sibling nested target namespaces (reg::net).
    structure_command(root, "add", "target", "net", {{"type", "STATIC"}, {"links", "reg_core"}}, true, false);
    structure_command(root, "edit", "target", "reg", {{"links", "reg_core,net"}}, true, false);
    write(root / "apps/reg/src/main.cpp",
          "#include <reg/reg_core.hpp>\n#include <reg/net/net_lib.hpp>\n"
          "int main() { reg::initialize(); reg::net::initialize(); return 0; }\n");
    structure_command(root, "edit", "target", "reg_core", {{"namespace", "core_ns"}}, true, false);
    const auto app_main = read_text(root / "apps/reg/src/main.cpp");
    check(app_main.find("core_ns::initialize()") != std::string::npos &&
              app_main.find("reg::net::initialize()") != std::string::npos,
          "Renaming reg -> core_ns corrupted sibling namespace reg::net:\n" + app_main);

    // 6. add file does not hijack registered substring matches, case-only rename works, and status --sync
    // preserves public kit visibility on src/<kit>/*.cpp while ignoring stray .cpp under include/.
    structure_command(root, "add", "file", "age.hpp", {{"target", "reg_core"}, {"visibility", "internal"}}, true, false);
    check(fs::is_regular_file(root / "src/internal/age.hpp"), "add file age.hpp failed");
    structure_command(root, "edit", "file", "age.hpp", {{"name", "Age.hpp"}}, true, false);
    const auto after_rename = project_config(root);
    check(std::any_of(after_rename.at("files").begin(), after_rename.at("files").end(),
                      [](const Json& f) { return f.at("path") == "src/internal/Age.hpp"; }),
          "Case-only file rename age.hpp -> Age.hpp failed");

    structure_command(root, "add", "kit", "pubkit", {{"target", "reg_core"}, {"visibility", "public"}}, true, false);
    fs::create_directories(root / "src/pubkit");
    write(root / "src/pubkit/extra.cpp", "int pubkit_extra() { return 7; }\n");
    write(root / "include/core_ns/stray.cpp", "int stray() { return 0; }\n");
    {
        std::ostringstream json_out;
        auto* old_buf = std::cout.rdbuf(json_out.rdbuf());
        status_command(root, true, true, false, true);
        std::cout.rdbuf(old_buf);
        const auto sync_payload = Json::parse(json_out.str());
        check(sync_payload.at("ok") == true && sync_payload.at("synced") == true,
              "status --sync --json did not return valid ok payload");
    }
    fs::remove(root / "include/core_ns/stray.cpp");
    const auto after_sync = project_config(root);
    check(std::any_of(after_sync.at("files").begin(), after_sync.at("files").end(),
                      [](const Json& f) {
                          return f.at("path") == "src/pubkit/extra.cpp" &&
                                 f.at("visibility") == "public" && f.at("kit") == "pubkit";
                      }) &&
              std::none_of(after_sync.at("files").begin(), after_sync.at("files").end(),
                           [](const Json& f) { return f.at("path") == "include/core_ns/stray.cpp"; }),
          "status --sync public kit .cpp or stray include/*.cpp handling failed");

    // 7. Vendor multi-archive STATIC + RELEASE-first IMPORTED_CONFIGURATIONS, versioned .so.1 SHARED,
    // CMAKE ALIASED_TARGET resolution, external symlink rejection on --copy, and kit["vendors"] pruning.
    const auto ext_dir = root.parent_path() / (root.filename().string() + "-vendor-ext");
    fs::create_directories(ext_dir / "inc");
    fs::create_directories(ext_dir / "lib");
    fs::create_directories(ext_dir / "csub");
    write(ext_dir / "inc/m.hpp", "#pragma once\n");
    write(ext_dir / "lib/liba_d.a", "stub");
    write(ext_dir / "lib/liba.a", "stub");
    write(ext_dir / "lib/libb.a", "stub");
    write(ext_dir / "lib/libver.so.1", "stub");
    write(ext_dir / "csub/CMakeLists.txt", "add_library(csub_raw STATIC a.cpp)\nadd_library(csub::api ALIAS csub_raw)\n");
    vendor_command(root, "add", "multilib", {
        {"type", "STATIC"},
        {"include", (ext_dir / "inc").generic_string()},
        {"lib", "debug:" + (ext_dir / "lib/liba_d.a").generic_string() +
                ",release:" + (ext_dir / "lib/liba.a").generic_string() +
                "," + (ext_dir / "lib/libb.a").generic_string()},
        {"target", "reg_core"},
        {"kit", "pubkit"}
    }, true, false);
    vendor_command(root, "add", "vershared", {
        {"type", "SHARED"},
        {"lib", "linux:" + (ext_dir / "lib/libver.so.1").generic_string()},
        {"target", "reg_core"}
    }, true, false);
    vendor_command(root, "add", "csub", {
        {"type", "CMAKE"},
        {"sourceDir", (ext_dir / "csub").generic_string()},
        {"cmakeTarget", "csub::api"},
        {"defines", "CSUB_ACTIVE=1"},
        {"target", "reg_core"}
    }, true, false);
    const auto vcmake = read_text(root / ".cmint/cmake/Vendors.cmake");
    check(vcmake.find("IMPORTED_CONFIGURATIONS RELEASE DEBUG") != std::string::npos &&
              vcmake.find("MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE") != std::string::npos &&
              vcmake.find("INTERFACE_LINK_LIBRARIES") != std::string::npos &&
              vcmake.find("ALIASED_TARGET") != std::string::npos,
          "Vendors.cmake multi-archive / RELEASE-first / ALIASED_TARGET rendering mismatch:\n" + vcmake);

    // Unlinking all links from reg_core via edit target must prune kit["vendors"] on pubkit.
    structure_command(root, "edit", "target", "reg_core", {{"links", "-"}}, true, false);
    for (const auto& k : project_config(root).at("kits")) {
        if (k.at("name") == "pubkit") {
            check(!k.contains("vendors") || k.at("vendors").empty(),
                  "select_links failed to prune kit[\"vendors\"] when unlinking vendor from target");
        }
    }

#ifndef _WIN32
    const auto sym_dir = ext_dir / "bad_copy";
    fs::create_directories(sym_dir);
    write(ext_dir / "outside_secret.txt", "secret");
    fs::create_symlink(ext_dir / "outside_secret.txt", sym_dir / "leak.hpp");
    rejects([&] {
        vendor_command(root, "add", "badsym", {
            {"type", "INTERFACE"},
            {"include", sym_dir.generic_string()},
            {"copy", true},
            {"target", "reg_core"}
        }, true, false);
    }, "symlink");
#endif
    fs::remove_all(ext_dir);
}

void force_remove_and_target_rename(const fs::path& root) {
    // 1. Renaming xxxx_core + namespace updates target links, public header dir, #includes,
    //    generated export/version includes, EXPORT/VERSION macros, and CMINT_* include guards.
    const auto rename_proj = root / "rename-core";
    auto cfg = default_config("cpplearn");
    cfg["tests"] = true;
    save_project(rename_proj, cfg, Json::object(), true, false);
    const auto lib_hdr_orig = read_text(rename_proj / "include/cpplearn/cpplearn_core.hxx");
    write(rename_proj / "include/cpplearn/cpplearn_core.hxx",
          "#include <cpplearn/version.hxx>\n" + lib_hdr_orig +
          "\ninline int ver_probe() { return CPPLEARN_VERSION_MAJOR; }\n");
    structure_command(rename_proj, "add", "kit", "utils",
                      {{"target", "cpplearn_core"}, {"visibility", "public"}}, true, false);
    structure_command(rename_proj, "add", "class", "Widget", {{"kit", "utils"}}, true, false);

    structure_command(rename_proj, "edit", "target", "cpplearn_core",
                      {{"name", "engine"}, {"namespace", "engine"}}, true, false);

    check(!fs::exists(rename_proj / "include/cpplearn") &&
              fs::exists(rename_proj / "include/engine/engine_lib.hxx") &&
              !fs::exists(rename_proj / "include/engine/cpplearn_core.hxx") &&
              fs::exists(rename_proj / "src/engine_lib.cxx") &&
              !fs::exists(rename_proj / "src/cpplearn_core.cxx") &&
              fs::exists(rename_proj / "include/engine/utils/utils_kit.hxx") &&
              fs::exists(rename_proj / "include/engine/utils/widget.hxx"),
          "Target namespace rename must move public headers, rename target entry files, and prune old empty include directory");
    const auto moved_hdr = read_text(rename_proj / "include/engine/engine_lib.hxx");
    check(moved_hdr.find("CMINT_INCLUDE_ENGINE_ENGINE_LIB_HXX_INCLUDED") != std::string::npos &&
              moved_hdr.find("CMINT_INCLUDE_CPPLEARN_CPPLEARN_CORE_HXX_INCLUDED") == std::string::npos &&
              moved_hdr.find("#include <engine/export.hxx>") != std::string::npos &&
              moved_hdr.find("#include <engine/version.hxx>") != std::string::npos &&
              moved_hdr.find("ENGINE_EXPORT") != std::string::npos &&
              moved_hdr.find("ENGINE_VERSION_MAJOR") != std::string::npos &&
              moved_hdr.find("namespace engine") != std::string::npos,
          "Renamed core header must update include guard, export/version includes, macros, and namespace:\n" + moved_hdr);
    const auto moved_cls_hdr = read_text(rename_proj / "include/engine/utils/widget.hxx");
    check(moved_cls_hdr.find("#include <engine/export.hxx>") != std::string::npos &&
              moved_cls_hdr.find("class ENGINE_EXPORT Widget") != std::string::npos &&
              moved_cls_hdr.find("namespace engine::utils") != std::string::npos &&
              moved_cls_hdr.find("CMINT_INCLUDE_ENGINE_UTILS_WIDGET_HXX_INCLUDED") != std::string::npos,
          "Renamed core kit class header must update export macro, namespace, and include guard:\n" + moved_cls_hdr);
    const auto smoke_after = read_text(rename_proj / "tests/smoke.cxx");
    check(smoke_after.find("#include <engine/engine_lib.hxx>") != std::string::npos &&
              smoke_after.find("engine::greeting()") != std::string::npos,
          "Smoke test must rewrite #include and namespace qualification after core rename:\n" + smoke_after);

    // 2. --remove-link / --add-link and cross-target kit dependency auto-pruning.
    structure_command(rename_proj, "add", "kit", "appkit",
                      {{"target", "cpplearn"}, {"depends", "utils"}}, true, false);
    structure_command(rename_proj, "edit", "target", "cpplearn",
                      {{"removeLink", "engine"}}, true, false);
    {
        const auto cur = project_config(rename_proj);
        check(cur.at("targets").at(1).at("links").empty(),
              "--remove-link must unlink engine from cpplearn");
        for (const auto& k : cur.at("kits")) {
            if (k.at("name") == "appkit")
                check(k.at("depends").empty(), "--remove-link must prune cross-target kit depends");
        }
    }
    rejects([&] {
        structure_command(rename_proj, "edit", "target", "cpplearn",
                          {{"removeLink", "engine"}}, true, false);
    }, "Link not found");
    structure_command(rename_proj, "edit", "target", "cpplearn",
                      {{"addLink", "engine"}}, true, false);
    structure_command(rename_proj, "edit", "kit", "appkit",
                      {{"depends", "utils"}}, true, false);

    // 3. Force-removing a depended-on kit auto-unlinks dependent kits.
    rejects([&] {
        structure_command(rename_proj, "remove", "kit", "utils", Json::object(), true, false);
    }, "still depended on by kit");
    structure_command(rename_proj, "remove", "kit", "utils", {{"force", true}}, true, false);
    check(!fs::exists(rename_proj / "include/engine/utils/widget.hxx"),
          "remove kit --force must delete kit files and unlink dependent kits");

    // 4. Force-removing engine (the core library) auto-unlinks cpplearn AND removes dependent smoke test.
    rejects([&] {
        structure_command(rename_proj, "remove", "target", "engine", Json::object(), true, false);
    }, "still has test");
    structure_command(rename_proj, "remove", "target", "engine", {{"force", true}}, true, false);
    {
        const auto cur = project_config(rename_proj);
        check(cur.at("targets").size() == 1 &&
                  cur.at("targets").at(0).at("name") == "cpplearn" &&
                  cur.at("targets").at(0).at("links").empty() &&
                  cur.at("testCases").empty() &&
                  !fs::exists(rename_proj / "include/engine/engine_lib.hxx") &&
                  !fs::exists(rename_proj / "src/engine_lib.cxx") &&
                  !fs::exists(rename_proj / "tests/smoke.cxx"),
              "remove target --force must remove core library, unlink exe, and remove dependent smoke test");
    }

    // 5. Removing core library on a project with tests=false still allows enabling tests later.
    const auto no_test_proj = root / "no-test-core-removed";
    save_project(no_test_proj, default_config("plain"), Json::object(), true, false);
    structure_command(no_test_proj, "remove", "target", "plain_core", {{"force", true}}, true, false);
    auto after_rm = project_config(no_test_proj);
    after_rm["tests"] = true;
    reconcile_structure(after_rm);
    validate_config(after_rm);
    check(after_rm.at("testCases").size() == 1 &&
              after_rm.at("testCases").at(0).at("target") == "plain",
          "Enabling tests after removing primary core library must fall back to executable smoke test");
}

void batch1_audit_regressions(const fs::path& root) {
    auto cfg = default_config("b1app");
    cfg["tests"] = true;
    save_project(root, cfg, Json::object(), true, false);

    // 1. edit target --add-link --scope / --remove-link --scope must not clobber defineScopes or other linkScopes.
    structure_command(root, "add", "target", "util", {{"type", "STATIC"}}, true, false);
    structure_command(root, "edit", "target", "b1app_core",
                      {{"addDefine", "PUB_DEF=1"}, {"scope", "PUBLIC"}}, true, false);
    structure_command(root, "edit", "target", "b1app_core",
                      {{"addLink", "util"}, {"scope", "PRIVATE"}}, true, false);
    {
        const auto cur = project_config(root);
        const auto& core = [&]() -> const Json& {
            for (const auto& t : cur.at("targets"))
                if (t.at("name") == "b1app_core") return t;
            throw std::runtime_error("missing b1app_core");
        }();
        check(core.at("defineScopes").at("PUB_DEF=1") == "PUBLIC" &&
                  core.at("linkScopes").at("util") == "PRIVATE",
              "--add-link --scope must not overwrite existing defineScopes");
    }
    structure_command(root, "edit", "target", "b1app",
                      {{"addLink", "util"}, {"scope", "PRIVATE"}}, true, false);
    structure_command(root, "edit", "target", "b1app",
                      {{"removeLink", "util"}, {"scope", "PUBLIC"}}, true, false);
    {
        const auto cur = project_config(root);
        const auto& app = [&]() -> const Json& {
            for (const auto& t : cur.at("targets"))
                if (t.at("name") == "b1app") return t;
            throw std::runtime_error("missing b1app");
        }();
        check(app.at("linkScopes").value("b1app_core", std::string("PRIVATE")) == "PRIVATE",
              "--remove-link --scope must not overwrite remaining linkScopes");
    }

    // 2. edit class --template without --yes/templateParams/splitTemplate uses edit_yes (non-interactive).
    structure_command(root, "add", "class", "Widget", {{"target", "b1app_core"}, {"visibility", "public"}}, true, false);
    structure_command(root, "edit", "class", "Widget", {{"template", true}}, false, false);
    {
        const auto cur = project_config(root);
        const auto& cls = cur.at("classes").at(0);
        check(cls.at("template") == true && !cls.value("splitTemplate", false),
              "edit class --template without --yes must not prompt and must default to non-split template");
    }

    // 3. remove file --force detaches split .tpp and removes owning class for non-template / header files.
    structure_command(root, "edit", "class", "Widget", {{"splitTemplate", true}}, true, false);
    structure_command(root, "remove", "file", "widget.tpp", {{"force", true}}, true, false);
    {
        const auto cur = project_config(root);
        check(cur.at("classes").size() == 1 && cur.at("classes").at(0).at("source") == "" &&
                  !cur.at("classes").at(0).contains("splitTemplate") &&
                  !fs::exists(root / "include/b1app/widget.tpp"),
              "remove file <tpp> --force must detach split template from class");
    }
    structure_command(root, "remove", "file", "widget.hxx", {{"force", true}}, true, false);
    check(project_config(root).at("classes").empty() && !fs::exists(root / "include/b1app/widget.hxx"),
          "remove file <class_header> --force must remove owning class");

    // 4. Unrelated missing file on disk must not block rename; move() syncs pch & assets.
    structure_command(root, "add", "file", "pch.hxx", {{"target", "b1app_core"}, {"visibility", "internal"}}, true, false);
    structure_command(root, "add", "file", "stray.cxx", {{"target", "b1app_core"}, {"visibility", "internal"}}, true, false);
    structure_command(root, "edit", "target", "b1app_core",
                      {{"pch", "src/internal/pch.hxx"}, {"assets", "src/internal/pch.hxx:data/pch.hxx"}}, true, false);
    fs::remove(root / "src/stray.cxx");
    rejects([&] {
        structure_command(root, "edit", "file", "pch.hxx", {{"name", "sub/precompiled.hxx"}}, false, false);
    }, "Registered source missing");
    structure_command(root, "remove", "file", "stray.cxx", Json::object(), true, false);
    structure_command(root, "edit", "file", "pch.hxx", {{"name", "sub/precompiled.hxx"}}, true, false);
    {
        const auto cur = project_config(root);
        const auto& core = [&]() -> const Json& {
            for (const auto& t : cur.at("targets"))
                if (t.at("name") == "b1app_core") return t;
            throw std::runtime_error("missing b1app_core");
        }();
        check(fs::exists(root / "src/internal/sub/precompiled.hxx") &&
                  core.at("pch").at(0) == "src/internal/sub/precompiled.hxx" &&
                  core.at("assets").at(0) == "src/internal/sub/precompiled.hxx:data/pch.hxx",
              "Relative file move sub/precompiled.hxx did not update pch/assets:\n" + core.dump(2));
    }

    // 5. Runner target build flags allowed via edit target while structural runner edits remain blocked;
    //    test name collision & retarget kit pruning work.
    structure_command(root, "add", "test", "unit-one", {{"target", "util"}, {"type", "unit"}}, true, false);
    rejects([&] {
        structure_command(root, "add", "test", "util", {{"target", "util"}, {"type", "unit"}}, true, false);
    }, "collides with existing target");
    structure_command(root, "edit", "target", "unit-one", {{"addDefine", "UNIT_FAST=1"}}, true, false);
    rejects([&] {
        structure_command(root, "edit", "target", "unit-one", {{"name", "unit-bad"}}, true, false);
    }, "manage a test runner");

    // 6. split_csv_quoted rejects unclosed quotes; path helpers collapse // and /./ and reject trailing '.'/' '.
    rejects([&] {
        structure_command(root, "edit", "target", "b1app_core", {{"addDefine", "\"unclosed"}}, true, false);
    }, "Unclosed double quote");
    rejects([&] {
        structure_command(root, "edit", "target", "b1app_core", {{"assets", "a//b/./c,a/b/c"}}, true, false);
    }, "Duplicate target asset entry");
    rejects([&] {
        structure_command(root, "edit", "target", "b1app_core", {{"assets", "dir/foo."}}, true, false);
    }, "Asset source path must be project-relative");
    rejects([&] {
        structure_command(root, "edit", "target", "b1app_core", {{"pch", "dir /foo.hpp"}}, true, false);
    }, "Invalid or duplicate target pch header");
}

void batch2_audit_regressions(const fs::path& root) {
    fs::create_directories(root);
    auto cfg = default_config("b2demo");
    cfg["tests"] = true;
    save_project(root, cfg, Json::object(), true, false);
    structure_command(root, "add", "kit", "pubkit", {{"target", "b2demo_core"}, {"visibility", "public"}}, true, false);
    structure_command(root, "add", "target", "helper", {{"type", "STATIC"}}, true, false);

    // 1. Deps --kit honours public kit default PUBLIC; --add-target preserves existing PUBLIC.
    deps_command(root, "add", "fmt", {
        {"kit", "pubkit"},
        {"noInstall", true}
    }, true, false);
    {
        const auto cur = project_config(root);
        check(cur.at("targets").at(0).at("linkScopes").at("fmt::fmt") == "PUBLIC",
              "deps add --kit on public kit must default to PUBLIC");
    }
    deps_command(root, "edit", "fmt", {
        {"addTarget", "b2demo_core"},
        {"noInstall", true}
    }, true, false);
    {
        const auto cur = project_config(root);
        check(cur.at("targets").at(0).at("linkScopes").at("fmt::fmt") == "PUBLIC",
              "deps edit --add-target without --scope must preserve existing PUBLIC scope");
    }
    // Feature-only mapping edit without target list change preserves partial per-target links/scopes.
    deps_command(root, "edit", "fmt", {
        {"features", "unicode"},
        {"noInstall", true}
    }, true, false);
    check(project_config(root).at("targets").at(0).at("linkScopes").at("fmt::fmt") == "PUBLIC",
          "update_dep_mapping must preserve scope when targets are unchanged");

    // 2. Duplicate imported target across deps and dep-vs-project-target collisions are rejected.
    rejects([&] {
        deps_command(root, "add", "fmtlib", {
            {"package", "OtherFmt"},
            {"targets", "fmt::fmt"},
            {"noInstall", true}
        }, true, false);
    }, "Duplicate CMake imported target across dependencies");
    rejects([&] {
        deps_command(root, "add", "fakeport", {
            {"package", "FakePort"},
            {"targets", "helper"},
            {"noInstall", true}
        }, true, false);
    }, "collides with project target");

    // 3. Vendor duplicate prefix rejection, irrelevant type-flag rejection, platform-guarded PREFIX & CMAKE export.
    const auto ext = root.parent_path() / "b2_ext";
    fs::create_directories(ext / "inc");
    fs::create_directories(ext / "sub");
    write(ext / "inc/h.hpp", "#pragma once\n");
    write(ext / "sub/CMakeLists.txt", "add_library(sub_lib STATIC empty.cpp)\nadd_library(sub::lib ALIAS sub_lib)\n");
    write(ext / "sub/empty.cpp", "int sub_fn() { return 1; }\n");

    rejects([&] {
        vendor_command(root, "add", "baddup", {
            {"type", "INTERFACE"},
            {"include", "win:macos:" + (ext / "inc").generic_string()},
            {"target", "b2demo_core"}
        }, true, false);
    }, "Duplicate platform prefix");

    rejects([&] {
        vendor_command(root, "add", "badpkg", {
            {"type", "INTERFACE"},
            {"include", (ext / "inc").generic_string()},
            {"package", "WrongPkg"},
            {"target", "b2demo_core"}
        }, true, false);
    }, "cannot specify --package");

    // Platform-prefixed PREFIX & CMAKE vendors emit guards and $<BUILD_INTERFACE:...> for exported libraries.
    vendor_command(root, "add", "win_sdk", {
        {"type", "PREFIX"},
        {"prefixDir", "win:C:/WinSDK"},
        {"package", "WinSdk"},
        {"cmakeTarget", "WinSdk::core"},
        {"target", "b2demo_core"},
        {"scope", "PUBLIC"}
    }, true, false);
    vendor_command(root, "add", "local_sub", {
        {"type", "CMAKE"},
        {"sourceDir", (ext / "sub").generic_string()},
        {"cmakeTarget", "sub::lib"},
        {"copy", true},
        {"target", "helper"},
        {"scope", "PUBLIC"}
    }, true, false);
    const auto vcmake = read_text(root / ".cmint/cmake/Vendors.cmake");
    check(vcmake.find("if(WIN32)\n    list(PREPEND CMAKE_PREFIX_PATH") != std::string::npos,
          "Platform-prefixed PREFIX vendor must emit if(WIN32) guard in Vendors.cmake:\n" + vcmake);
    const auto pkg_in = read_text(root / ".cmint/cmake/PackageConfig.cmake.in");
    check(pkg_in.find("find_dependency(WinSdk CONFIG)") != std::string::npos,
          "PackageConfig.cmake.in must propagate PREFIX vendor find_dependency:\n" + pkg_in);
    const auto helper_cmake = read_text(root / ".cmint/cmake/targets/helper.cmake");
    check(helper_cmake.find("$<BUILD_INTERFACE:sub::lib>") != std::string::npos,
          "Exported library linking CMAKE vendor must use $<BUILD_INTERFACE:...:\n" + helper_cmake);

    // 4. Unmanaged directory in third_party/ is NOT deleted by remove --delete-files; copied dir shared by another vendor is protected;
    //    and non-host foreign --copy path is skipped cleanly instead of crashing.
    fs::create_directories(root / "third_party/unmanaged_hdr/include");
    write(root / "third_party/unmanaged_hdr/include/u.hpp", "#pragma once\n");
    vendor_command(root, "add", "unmanaged_hdr", {
        {"type", "INTERFACE"},
        {"include", "third_party/unmanaged_hdr/include"},
        {"target", "helper"}
    }, true, false);
    vendor_command(root, "remove", "unmanaged_hdr", {{"deleteFiles", true}}, true, false);
    check(fs::exists(root / "third_party/unmanaged_hdr/include/u.hpp"),
          "vendor remove --delete-files must NOT delete unmanaged directories not created by --copy");

    // Mixed internal + external --copy works, and non-host win:C:/... is skipped instead of throwing NotFound on non-Windows.
#ifndef _WIN32
    vendor_command(root, "add", "mixed_if", {
        {"type", "STATIC"},
        {"include", "third_party/local_sub"},
        {"lib", "win:C:/SDK/missing.lib"},
        {"copy", true},
        {"target", "b2demo_core"}
    }, true, false);
    vendor_command(root, "remove", "local_sub", {{"deleteFiles", true}}, true, false);
    check(fs::exists(root / "third_party/local_sub/empty.cpp"),
          "vendor remove --delete-files must protect directory still referenced by mixed_if");
#endif

    // 5. Assets.cmake wraps install() inside if(PROJECT_IS_TOP_LEVEL).
    write(root / "assets_data.txt", "hello\n");
    structure_command(root, "edit", "target", "b2demo_core", {{"assets", "assets_data.txt"}}, true, false);
    const auto assets_cmake = read_text(root / ".cmint/cmake/Assets.cmake");
    check(assets_cmake.find("if(PROJECT_IS_TOP_LEVEL AND EXISTS") != std::string::npos,
          "Assets.cmake install() must be guarded by PROJECT_IS_TOP_LEVEL:\n" + assets_cmake);

#ifndef _WIN32
    // Relative symlink rewrite when copying vendor directory containing an internal absolute symlink.
    const auto sym_src = ext / "sym_pkg";
    fs::create_directories(sym_src / "include");
    write(sym_src / "include/real.hpp", "#pragma once\n");
    fs::create_symlink(sym_src / "include/real.hpp", sym_src / "include/alias.hpp");
    vendor_command(root, "add", "sym_ok", {
        {"type", "INTERFACE"},
        {"include", (sym_src / "include").generic_string()},
        {"copy", true},
        {"target", "b2demo_core"}
    }, true, false);
    const auto copied_link = root / "third_party/sym_ok/include/alias.hpp";
    check(fs::is_symlink(fs::symlink_status(copied_link)) && !fs::read_symlink(copied_link).is_absolute(),
          "Copied internal absolute symlink must be rewritten as relative");
#endif
    fs::remove_all(ext);
}

void batch3_audit_regressions(const fs::path& root) {
    fs::create_directories(root);

    // 1. Failed creation cleans up .cmint/ and empty directories so retry succeeds cleanly.
    const auto retry_dir = root / "retry-create";
    {
        auto bad_cfg = default_config("b3retry");
        rejects([&] {
            save_project(retry_dir, bad_cfg, Json::object(), true, false, {{"bad/path.cpp", "int x;"}});
        }, "Source operation cannot modify");
        check(!fs::exists(retry_dir),
              "Failed save_project(..., creating=true) must remove newly created root & .cmint dirs");
        save_project(retry_dir, bad_cfg, Json::object(), true, false);
        check(fs::exists(retry_dir / ".cmint/state.json"),
              "Retry save_project after failed creation must succeed");
    }

    const auto proj = root / "b3app";
    auto cfg = default_config("b3app");
    cfg["tests"] = true;
    save_project(proj, cfg, Json::object(), true, false);

    // 2. Dependencies.cmake no longer emits unused dead cmint_dependencies helper.
    const auto deps_cmake = read_text(proj / ".cmint/cmake/Dependencies.cmake");
    check(deps_cmake.find("cmint_dependencies") == std::string::npos,
          "Dependencies.cmake should not emit unused cmint_dependencies function:\n" + deps_cmake);

    // 3. Namespace rename preserves obj.b3app and ptr->b3app member accesses.
    const auto lib_cxx = proj / "src/b3app_core.cxx";
    write(lib_cxx,
          "#include <b3app/b3app_core.hxx>\n"
          "struct Holder { int b3app; };\n"
          "namespace b3app { int probe() { Holder h{1}; Holder* p = &h; return h.b3app + p->b3app + static_cast<int>(b3app::greeting().size()); } }\n");
    structure_command(proj, "edit", "target", "b3app_core", {{"namespace", "corens"}}, true, false);
    const auto updated_cxx = read_text(lib_cxx);
    check(updated_cxx.find("namespace corens") != std::string::npos &&
              updated_cxx.find("corens::greeting()") != std::string::npos &&
              updated_cxx.find("h.b3app") != std::string::npos &&
              updated_cxx.find("p->b3app") != std::string::npos,
          "Namespace rename must rewrite qualifiers while preserving member accesses:\n" + updated_cxx);

    // 4. change_class_export works on struct with a preceding forward declaration.
    structure_command(proj, "add", "kit", "net", {{"target", "b3app_core"}, {"visibility", "internal"}}, true, false);
    structure_command(proj, "add", "class", "Packet", {{"kit", "net"}}, true, false);
    const auto pkt_hdr = proj / "src/internal/net/packet.hxx";
    write(pkt_hdr,
          "#pragma once\n"
          "// comment before define\n"
          "namespace corens::net {\n"
          "struct Packet;\n"
          "struct Packet {\n"
          "    int id{};\n"
          "};\n"
          "}\n");
    structure_command(proj, "edit", "kit", "net", {{"visibility", "public"}}, true, false);
    const auto moved_pkt = read_text(proj / "include/corens/net/packet.hxx");
    check(moved_pkt.find("struct Packet;") != std::string::npos &&
              moved_pkt.find("struct CORENS_EXPORT Packet") != std::string::npos,
          "change_class_export failed on struct + forward declaration:\n" + moved_pkt);

    // 5. Header guard migration tolerates blank/comment lines between #ifndef and #define.
    structure_command(proj, "add", "file", "guard_gap.hxx", {{"target", "b3app_core"}, {"visibility", "internal"}}, true, false);
    const auto gap_hdr = proj / "src/internal/guard_gap.hxx";
    write(gap_hdr,
          "#ifndef CMINT_SRC_INTERNAL_GUARD_GAP_HXX_INCLUDED\n"
          "// spacing comment between ifndef and define\n"
          "\n"
          "#define CMINT_SRC_INTERNAL_GUARD_GAP_HXX_INCLUDED\n"
          "inline int gap_ok() { return 1; }\n"
          "#endif\n");
    auto cur_cfg = project_config(proj);
    cur_cfg["headerGuard"] = "pragma";
    const auto [mig_changes, mig_expected] = plan_header_guard_migration(proj, cur_cfg);
    check(mig_changes.contains("src/internal/guard_gap.hxx") &&
              mig_changes.at("src/internal/guard_gap.hxx").has_value() &&
              mig_changes.at("src/internal/guard_gap.hxx")->find("#pragma once") != std::string::npos,
          "plan_header_guard_migration failed when blank/comment lines separated #ifndef and #define");
    (void)mig_expected;

    // 6. eject_project atomically renames and removes .cmint/ without leaving staging dirs.
    eject_project(proj, true, false);
    check(!fs::exists(proj / ".cmint") && fs::exists(proj / "cmake/targets/b3app_core.cmake"),
          "eject_project must relocate .cmint/cmake and remove .cmint/");
    for (const auto& entry : fs::directory_iterator(proj)) {
        const auto fname = entry.path().filename().string();
        check(!fname.starts_with(".cmint.ejecting-"),
              "eject_project left temporary staging directory behind: " + fname);
    }
}

void batch4_audit_regressions() {
    const auto same_ver = upgrade_command(CMINT_VERSION, "", false, true, false, false);
    check(!same_ver.update_available && same_ver.target_version == CMINT_VERSION,
          "upgrade_command to current version should be a no-op without --force");

    rejects([&] { (void)upgrade_command("0.0.9", "", false, true, false, false); },
            "without --force");

    const auto dry_downgrade = upgrade_command("0.0.9", "~/custom-bin", false, false, true, false);
    check(dry_downgrade.target_version == "0.0.9",
          "upgrade_command --dry-run without --yes should preview cleanly without prompting");

    const auto launcher = find_compiler_launcher();
    check(launcher.empty() || launcher.find("/Cellar/") == std::string::npos,
          "find_compiler_launcher must preserve symlink instead of Cellar path: " + launcher);

#ifdef __APPLE__
    for (const auto& tc : discover_toolchains()) {
        check(!(tc.compiler == "/usr/bin/g++" && tc.family == "gcc"),
              "/usr/bin/g++ on macOS must not be mislabeled as gcc");
    }
#endif

#ifndef _WIN32
    rejects([&] { (void)run({"/bin/sh", "-c", "sleep 5"}, {}, {}, 1); }, "timed out");
#endif
}

void entry_file_naming_and_legacy_compat(const fs::path& root) {
    // 1. Kit, library target, and unit test entry-file naming edge cases.
    const auto proj = root / "entry-names";
    save_project(proj, default_config("naming"), Json::object(), true, false);

    structure_command(proj, "add", "kit", "mempoolsimple",
                      {{"target", "naming_core"}, {"visibility", "internal"}}, true, false);
    structure_command(proj, "add", "kit", "shared-fixtures",
                      {{"target", "naming_core"}, {"visibility", "public"}}, true, false);
    structure_command(proj, "add", "kit", "paged-kit",
                      {{"target", "naming_core"}, {"visibility", "internal"}}, true, false);
    structure_command(proj, "add", "kit", "kit",
                      {{"target", "naming_core"}, {"visibility", "internal"}}, true, false);

    check(fs::exists(proj / "src/internal/mempoolsimple/mempoolsimple_kit.hxx") &&
              fs::exists(proj / "src/mempoolsimple/mempoolsimple_kit.cxx"),
          "Normal kit must use <name>_kit.{hxx,cxx}");
    check(fs::exists(proj / "include/naming/shared-fixtures/shared_fixtures_kit.hxx") &&
              fs::exists(proj / "src/shared-fixtures/shared_fixtures_kit.cxx") &&
              read_text(proj / "src/shared-fixtures/shared_fixtures_kit.cxx")
                  .find("#include <naming/shared-fixtures/shared_fixtures_kit.hxx>") != std::string::npos,
          "Hyphenated public kit must normalize stem and use angle-bracket include");
    check(fs::exists(proj / "src/internal/paged-kit/paged_kit.hxx") &&
              fs::exists(proj / "src/paged-kit/paged_kit.cxx") &&
              !fs::exists(proj / "src/internal/paged-kit/paged_kit_kit.hxx"),
          "Kit ending with -kit must not double-suffix _kit_kit");
    check(fs::exists(proj / "src/internal/kit/kit_kit.hxx") &&
              fs::exists(proj / "src/kit/kit_kit.cxx") &&
              !fs::exists(proj / "src/internal/kit/kit.hxx"),
          "Kit named 'kit' must not create bare kit.hxx/kit.cxx");

    // 2. Kit rename rewrites cross-file #include, updates include guard, and preserves class/custom files.
    structure_command(proj, "add", "class", "PoolNode", {{"kit", "mempoolsimple"}}, true, false);
    structure_command(proj, "add", "file", "pool_custom.hxx",
                      {{"target", "naming_core"}, {"visibility", "internal"}, {"kit", "mempoolsimple"}}, true, false);
    const auto core_src = proj / "src/naming_core.cxx";
    write(core_src, "#include \"internal/mempoolsimple/mempoolsimple_kit.hxx\"\n" + read_text(core_src));
    structure_command(proj, "edit", "kit", "mempoolsimple",
                      {{"name", "arena-pool"}, {"namespace", "naming::arena_pool"}}, true, false);
    check(fs::exists(proj / "src/internal/arena-pool/arena_pool_kit.hxx") &&
              fs::exists(proj / "src/arena-pool/arena_pool_kit.cxx") &&
              fs::exists(proj / "src/internal/arena-pool/pool_node.hxx") &&
              fs::exists(proj / "src/internal/arena-pool/pool_custom.hxx") &&
              !fs::exists(proj / "src/internal/mempoolsimple/mempoolsimple_kit.hxx"),
          "Kit rename must rename entry file while keeping class and custom filenames intact");
    check(read_text(core_src).find("#include \"internal/arena-pool/arena_pool_kit.hxx\"") != std::string::npos,
          "Kit rename must rewrite cross-file #include to new kit entry header");
    check(read_text(proj / "src/internal/arena-pool/arena_pool_kit.hxx")
              .find("CMINT_SRC_INTERNAL_ARENA_POOL_ARENA_POOL_KIT_HXX_INCLUDED") != std::string::npos,
          "Kit rename must update include guard of renamed kit entry header");

    // 3. Library target named 'version' does not collide with generated version.hxx; 'lib' is never bare lib.hxx.
    structure_command(proj, "add", "target", "version", {{"type", "INTERFACE"}}, true, false);
    structure_command(proj, "add", "target", "lib", {{"type", "STATIC"}}, true, false);
    check(fs::exists(proj / "libraries/version/include/naming/version/version_lib.hxx") &&
              fs::exists(proj / "libraries/lib/include/naming/lib/lib_lib.hxx") &&
              fs::exists(proj / "libraries/lib/src/lib_lib.cxx"),
          "Library targets 'version' and 'lib' must use distinct *_lib entry filenames");

    // 4. Unit test rename automatically renames <old>_test.cxx -> <new>_test.cxx.
    structure_command(proj, "add", "test", "core-check", {{"target", "naming_core"}, {"type", "unit"}}, true, false);
    structure_command(proj, "add", "test", "parser_test", {{"target", "naming_core"}, {"type", "unit"}}, true, false);
    check(fs::exists(proj / "tests/core-check/src/core_check_test.cxx") &&
              fs::exists(proj / "tests/parser_test/src/parser_test.cxx") &&
              !fs::exists(proj / "tests/parser_test/src/parser_test_test.cxx"),
          "Unit tests must use <name>_test.cxx without double suffix");
    structure_command(proj, "edit", "test", "core-check", {{"name", "core-suite"}}, true, false);
    check(fs::exists(proj / "tests/core-suite/src/core_suite_test.cxx") &&
              !fs::exists(proj / "tests/core-check/src/core_check_test.cxx"),
          "Unit test rename must rename its entry source file");

    // 5. Legacy project compatibility: existing library.*/kit.*/tests/*/src/main.* stay intact without stray seeds.
    const auto legacy = root / "legacy-entry-names";
    auto lcfg = default_config("oldproj");
    lcfg["tests"] = false;
    initialize_structure(lcfg);
    lcfg["files"] = Json::array({
        {{"path", "src/library.cxx"}, {"target", "oldproj_core"}, {"visibility", "internal"}, {"kit", ""}},
        {{"path", "include/oldproj/library.hxx"}, {"target", "oldproj_core"}, {"visibility", "public"}, {"kit", ""}},
        {{"path", "src/internal/message.hxx"}, {"target", "oldproj_core"}, {"visibility", "internal"}, {"kit", ""}},
        {{"path", "apps/oldproj/src/main.cxx"}, {"target", "oldproj"}, {"visibility", "internal"}, {"kit", ""}},
        {{"path", "src/internal/mod/kit.hxx"}, {"target", "oldproj_core"}, {"visibility", "internal"}, {"kit", "mod"}},
        {{"path", "src/mod/kit.cxx"}, {"target", "oldproj_core"}, {"visibility", "internal"}, {"kit", "mod"}},
        {{"path", "tests/legacy-unit/src/main.cxx"}, {"target", "legacy-unit"}, {"visibility", "internal"}, {"kit", ""}}
    });
    lcfg["kits"].push_back({{"name", "mod"}, {"target", "oldproj_core"}, {"visibility", "internal"},
                            {"namespace", "oldproj::mod"}, {"template", false}, {"depends", Json::array()}});
    lcfg["targets"].push_back({{"name", "legacy-unit"}, {"kind", "EXECUTABLE"}, {"namespace", "oldproj::tests::legacy_unit"},
                               {"root", "tests/legacy-unit"}, {"links", Json::array({"oldproj_core"})},
                               {"linkScopes", Json::object()}, {"includePrefix", "oldproj/tests/legacy_unit"},
                               {"exportMacro", "OLDPROJ_TESTS_LEGACY_UNIT_EXPORT"}, {"test", true}});
    lcfg["testCases"] = Json::array({
        {{"name", "legacy-unit"}, {"target", "oldproj_core"}, {"type", "unit"},
         {"runner", "legacy-unit"}, {"enabled", true}, {"arguments", Json::array()}, {"timeout", 30}}
    });
    FileChanges legacy_sources{
        {"include/oldproj/library.hxx",
         guarded_header(lcfg, "include/oldproj/library.hxx",
                        "#include <string_view>\nnamespace oldproj { std::string_view greeting() noexcept; }\n")},
        {"src/internal/message.hxx",
         guarded_header(lcfg, "src/internal/message.hxx",
                        "namespace oldproj::detail { inline constexpr const char* message = \"hi\"; }\n")},
        {"src/library.cxx", "#include <oldproj/library.hxx>\nnamespace oldproj { std::string_view greeting() noexcept { return \"hi\"; } }\n"},
        {"apps/oldproj/src/main.cxx", "int main() { return 0; }\n"},
        {"src/internal/mod/kit.hxx", guarded_header(lcfg, "src/internal/mod/kit.hxx", "namespace oldproj::mod {}\n")},
        {"src/mod/kit.cxx", "#include \"../internal/mod/kit.hxx\"\nnamespace oldproj::mod {}\n"},
        {"tests/legacy-unit/src/main.cxx", "int main() { return 0; }\n"}
    };
    save_project(legacy, lcfg, Json::object(), true, false, legacy_sources);
    check(!fs::exists(legacy / "include/oldproj/oldproj_core.hxx") &&
              !fs::exists(legacy / "src/oldproj_core.cxx") &&
              fs::exists(legacy / "include/oldproj/library.hxx") &&
              fs::exists(legacy / "src/library.cxx"),
          "Legacy project must not receive stray *_core seed files");

    structure_command(legacy, "edit", "kit", "mod", {{"name", "mod2"}}, true, false);
    check(fs::exists(legacy / "src/internal/mod2/kit.hxx") &&
              fs::exists(legacy / "src/mod2/kit.cxx"),
          "Legacy kit rename must preserve legacy kit.{hxx,cxx} filenames");
    structure_command(legacy, "edit", "test", "legacy-unit", {{"name", "legacy-unit2"}}, true, false);
    check(fs::exists(legacy / "tests/legacy-unit2/src/main.cxx"),
          "Legacy unit test rename must preserve legacy main.cxx filename");
    structure_command(legacy, "remove", "kit", "mod2", Json::object(), true, false);
    check(!fs::exists(legacy / "src/internal/mod2/kit.hxx"),
          "Legacy kit removal must delete legacy kit files");

    auto lcfg_tests = project_config(legacy);
    lcfg_tests["tests"] = true;
    save_project(legacy, lcfg_tests, Json::object(), false, false);
    check(!fs::exists(legacy / "include/oldproj/oldproj_core.hxx") &&
              !fs::exists(legacy / "src/oldproj_core.cxx"),
          "Updating legacy project must not create stray *_core seed files");
}
}

int main() {
    const auto token = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    // macOS temp paths may start with /var, a system symlink to /private/var.
    const auto root = fs::canonical(fs::temp_directory_path()) / ("cmint-test-" + token);
    try {
        interactive_choices();
        exercise(root);
        structure(root / "structure");
        managed_tests(root / "managed-tests");
        compile_database(root / "database");
        ergonomics_and_toolchain(root / "ergonomics");
        path_probing(root / "path-probing");
        regression_hardening(root / "regressions");
        force_remove_and_target_rename(root / "force-and-rename");
        batch1_audit_regressions(root / "batch1-regressions");
        batch2_audit_regressions(root / "batch2-regressions");
        batch3_audit_regressions(root / "batch3-regressions");
        batch4_audit_regressions();
        entry_file_naming_and_legacy_compat(root / "entry-naming");
        fs::remove_all(root);
        std::cout << "All cmint tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\nTest fixture retained for diagnosis: " << root << '\n';
        return 1;
    }
}
