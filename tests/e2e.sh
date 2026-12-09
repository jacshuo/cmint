#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: tests/e2e.sh --cli <path-to-cmint> [--vcpkg-root <path>] [--report <path>] [--toolchain <id>]
       tests/e2e.sh <path-to-cmint> [options]

Cross-platform (macOS & Linux) end-to-end test runner for cmint.
EOF
}

CLI=""
VCPKG_ROOT_ARG="${VCPKG_ROOT:-}"
REPORT=""
TOOLCHAIN_ID=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --cli)
            CLI="${2:-}"
            shift 2
            ;;
        --vcpkg-root)
            VCPKG_ROOT_ARG="${2:-}"
            shift 2
            ;;
        --report)
            REPORT="${2:-}"
            shift 2
            ;;
        --toolchain)
            TOOLCHAIN_ID="${2:-}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            if [[ -z "$CLI" ]]; then
                CLI="$1"
                shift
            else
                echo "Unexpected argument: $1" >&2
                usage >&2
                exit 2
            fi
            ;;
    esac
done

if [[ -z "$CLI" ]]; then
    echo "Error: --cli <path-to-cmint> is required." >&2
    usage >&2
    exit 2
fi

UNAME_S="$(uname -s)"
if [[ "$UNAME_S" != "Darwin" && "$UNAME_S" != "Linux" ]]; then
    echo "Error: tests/e2e.sh supports macOS and Linux (detected: $UNAME_S); use tests/e2e.ps1 on Windows." >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPOSITORY="$(cd "$SCRIPT_DIR/.." && pwd)"

if [[ ! -x "$CLI" ]]; then
    echo "Error: CLI executable not found or not executable: $CLI" >&2
    exit 1
fi
CLI="$(cd "$(dirname "$CLI")" && pwd)/$(basename "$CLI")"

if [[ -z "$VCPKG_ROOT_ARG" || ! -f "$VCPKG_ROOT_ARG/scripts/buildsystems/vcpkg.cmake" ]]; then
    echo "Error: Set VCPKG_ROOT or pass --vcpkg-root pointing to a bootstrapped vcpkg checkout." >&2
    exit 1
fi
VCPKG_ROOT_ABS="$(cd "$VCPKG_ROOT_ARG" && pwd)"

for tool in python3 cmake ctest git clang-format; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Error: required tool not found on PATH: $tool" >&2
        exit 1
    fi
done

HAS_CLANG_TIDY=0
if command -v clang-tidy >/dev/null 2>&1; then
    HAS_CLANG_TIDY=1
elif [[ -x "/opt/homebrew/opt/llvm/bin/clang-tidy" ]]; then
    export PATH="/opt/homebrew/opt/llvm/bin:$PATH"
    HAS_CLANG_TIDY=1
fi

if [[ -z "$REPORT" ]]; then
    REPORT="$REPOSITORY/build/e2e-results.json"
fi
mkdir -p "$(dirname "$REPORT")"
REPORT="$(cd "$(dirname "$REPORT")" && pwd)/$(basename "$REPORT")"

WORK="$(mktemp -d "$REPOSITORY/build/e2e-XXXXXXXX")"
PROJECT="$WORK/project with spaces"
RECORDS_FILE="$WORK/.records.jsonl"
: > "$RECORDS_FILE"

ASSERTIONS=0
CHECKS=0
COMPLETED=0
FAILURE_MSG=""
LAST_OUT=""
LAST_ERR=""
LAST_CODE=0

cleanup() {
    local exit_code=$?
    if [[ $exit_code -ne 0 && -z "$FAILURE_MSG" ]]; then
        FAILURE_MSG="Script exited with code $exit_code"
    fi
    python3 - "$RECORDS_FILE" "$REPORT" "$COMPLETED" "$FAILURE_MSG" "$WORK" "$ASSERTIONS" <<'PY' || true
import json, sys
records_file, report_path, completed, failure, fixture, assertions = sys.argv[1:7]
results = []
try:
    with open(records_file, "r", encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if line:
                results.append(json.loads(line))
except FileNotFoundError:
    pass
payload = {
    "passed": completed == "1",
    "failure": None if not failure else failure,
    "fixture": fixture,
    "checks": len(results),
    "assertions": int(assertions),
    "results": results,
}
with open(report_path, "w", encoding="utf-8") as fh:
    json.dump(payload, fh, indent=2)
    fh.write("\n")
PY
    if [[ -d "$WORK" ]]; then
        chmod -R u+rwX "$WORK" 2>/dev/null || true
        rm -rf "$WORK"
    fi
    if [[ -e "$WORK" ]]; then
        echo "Fixture cleanup failed: $WORK" >&2
        exit 1
    fi
    echo "Temporary project removed. Report: $REPORT"
}
trap cleanup EXIT

fail() {
    FAILURE_MSG="$1"
    echo "FAILED: $1" >&2
    exit 1
}

assert_true() {
    local cond="$1"
    local msg="$2"
    ASSERTIONS=$((ASSERTIONS + 1))
    if [[ "$cond" != "1" ]]; then
        fail "ASSERTION FAILED: $msg"
    fi
}

write_fixture() {
    local path="$1"
    local text="$2"
    mkdir -p "$(dirname "$path")"
    printf '%s' "$text" > "$path"
}

snapshot_dir() {
    python3 - "$1" <<'PY'
import hashlib, os, sys
root = sys.argv[1]
entries = []
for dirpath, dirnames, filenames in os.walk(root):
    dirnames.sort()
    filenames.sort()
    for name in filenames:
        full = os.path.join(dirpath, name)
        if os.path.islink(full):
            rel = os.path.relpath(full, root)
            entries.append(f"{rel}:SYMLINK:{os.readlink(full)}")
            continue
        rel = os.path.relpath(full, root)
        h = hashlib.sha256()
        with open(full, "rb") as fh:
            for chunk in iter(lambda: fh.read(65536), b""):
                h.update(chunk)
        entries.append(f"{rel}:{h.hexdigest()}")
entries.sort()
print("\n".join(entries))
PY
}

# invoke_check [--error REGEX] [--input TEXT] [--exe PATH] [--cwd DIR] -- [args...]
invoke_check() {
    local err_pat=""
    local input_text=""
    local exe="$CLI"
    local cwd="$REPOSITORY"
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --error) err_pat="$2"; shift 2 ;;
            --input) input_text="$2"; shift 2 ;;
            --exe) exe="$2"; shift 2 ;;
            --cwd) cwd="$2"; shift 2 ;;
            --) shift; break ;;
            *) break ;;
        esac
    done

    local out_file="$WORK/.last_out"
    local err_file="$WORK/.last_err"
    local status=0
    python3 - "$exe" "$cwd" "$VCPKG_ROOT_ABS" "$err_pat" "$RECORDS_FILE" "$out_file" "$err_file" "$input_text" "$@" <<'PY' || status=$?
import json, os, re, subprocess, sys, time

exe, cwd, vcpkg_root, err_pat, records_file, out_file, err_file, input_text = sys.argv[1:9]
args = sys.argv[9:]
env = os.environ.copy()
env["VCPKG_ROOT"] = vcpkg_root
start = time.monotonic()
try:
    proc = subprocess.run(
        [exe] + args,
        input=input_text,
        capture_output=True,
        text=True,
        cwd=cwd,
        env=env,
        timeout=240,
    )
except subprocess.TimeoutExpired:
    print(f"Timed out: {exe} {' '.join(args)}", file=sys.stderr)
    sys.exit(124)

elapsed = time.monotonic() - start
out = proc.stdout or ""
err = proc.stderr or ""
code = proc.returncode
with open(out_file, "w", encoding="utf-8") as fh:
    fh.write(out)
with open(err_file, "w", encoding="utf-8") as fh:
    fh.write(err)

if err_pat:
    passed = (code != 0) and (re.search(err_pat, out + err, re.IGNORECASE | re.DOTALL) is not None)
else:
    passed = (code == 0)

label = f"{os.path.basename(exe)} {' '.join(args)}".strip()
record = {
    "command": label,
    "arguments": args,
    "executable": exe,
    "passed": passed,
    "exit": code,
    "seconds": round(elapsed, 4),
    "expectedError": err_pat,
    "stdout": out,
    "stderr": err,
}
with open(records_file, "a", encoding="utf-8") as fh:
    fh.write(json.dumps(record) + "\n")

if not passed:
    print(f"FAILED: {label}\nExpected error: {err_pat}\nExit: {code}\n{out}\n{err}", file=sys.stderr)
    sys.exit(1)
PY
    LAST_OUT="$(cat "$out_file" 2>/dev/null || true)"
    LAST_ERR="$(cat "$err_file" 2>/dev/null || true)"
    if [[ $status -ne 0 ]]; then
        fail "Command check failed: $exe $*"
    fi
    CHECKS=$((CHECKS + 1))
    echo "PASS [$CHECKS] $(basename "$exe") $*"
}

check_unchanged() {
    local before after
    before="$(snapshot_dir "$PROJECT")"
    invoke_check "$@"
    after="$(snapshot_dir "$PROJECT")"
    [[ "$before" == "$after" ]] && assert_true 1 "unchanged" || assert_true 0 "Operation modified files: $*"
    [[ ! -e "$PROJECT/.cmint/lock" ]] && assert_true 1 "no lock" || assert_true 0 "Project lock leaked"
}

json_eval() {
    python3 - "$1" "$2" <<'PY'
import json, sys
data = json.loads(sys.argv[1])
expr = sys.argv[2]
print(eval(expr, {"__builtins__": {"len": len, "any": any, "all": all, "str": str, "int": int}}, {"data": data}))
PY
}

regex_match() {
    python3 - "$1" "$2" <<'PY'
import re, sys
print("1" if re.search(sys.argv[2], sys.argv[1], re.MULTILINE | re.IGNORECASE) else "0")
PY
}

# Resolve a working C++ toolchain ID (preferring clang++/g++ and excluding ccache) if not explicitly passed.
if [[ -z "$TOOLCHAIN_ID" ]]; then
    DOCTOR_OUT="$("$CLI" doctor 2>&1 || true)"
    TOOLCHAIN_ID="$(python3 - "$DOCTOR_OUT" <<'PY'
import os, re, sys
text = sys.argv[1]
blocks = re.findall(r"\[(\d+)\][^\n]*\n\s+([^\n]+)", text)
for tid, path in blocks:
    base = os.path.basename(path.strip()).lower()
    if "ccache" not in path.lower() and ("++" in base):
        print(tid)
        sys.exit(0)
for tid, path in blocks:
    if "ccache" not in path.lower():
        print(tid)
        sys.exit(0)
if blocks:
    print(blocks[0][0])
PY
)"
fi
echo "Using CLI: $CLI"
echo "Using VCPKG_ROOT: $VCPKG_ROOT_ABS"
echo "Using toolchain ID: ${TOOLCHAIN_ID:-auto}"
echo "clang-tidy available: $HAS_CLANG_TIDY"

# 1. Discover every public subcommand and exercise both supported help forms.
invoke_check --
invoke_check -- --version
invoke_check -- --help

LEAF_COMMANDS_FILE="$WORK/.leaf_commands"
: > "$LEAF_COMMANDS_FILE"

discover_queue_file="$WORK/.queue"
python3 - "$LAST_OUT" "$discover_queue_file" <<'PY'
import re, sys
cmds = re.findall(r"(?m)^  ([a-z][a-z-]+)\s{2,}", sys.argv[1])
with open(sys.argv[2], "w", encoding="utf-8") as fh:
    for c in cmds:
        fh.write(c + "\n")
PY

while [[ -s "$discover_queue_file" ]]; do
    current_path="$(head -n 1 "$discover_queue_file")"
    tail -n +2 "$discover_queue_file" > "$discover_queue_file.tmp"
    mv "$discover_queue_file.tmp" "$discover_queue_file"
    read -r -a parts <<< "$current_path"
    invoke_check -- "${parts[@]}" --help
    scoped_out="$LAST_OUT"
    invoke_check -- help "${parts[@]}"
    alias_out="$LAST_OUT"
    [[ "$scoped_out" == "$alias_out" ]] && assert_true 1 "help match $current_path" || assert_true 0 "Help mismatch: $current_path"
    children="$(python3 - "$scoped_out" <<'PY'
import re, sys
for m in re.findall(r"(?m)^  ([a-z][a-z-]+)\s{2,}", sys.argv[1]):
    print(m)
PY
)"
    if [[ -z "$children" ]]; then
        echo "$current_path" >> "$LEAF_COMMANDS_FILE"
    else
        while IFS= read -r child; do
            [[ -n "$child" ]] && echo "$current_path $child" >> "$discover_queue_file"
        done <<< "$children"
    fi
done

invoke_check --error "Unknown" -- help not-a-command
invoke_check -- completion bash
invoke_check -- completion zsh
invoke_check --error "not expected" -- not-a-command
invoke_check --error "subcommand" -- add
invoke_check --error "requires" -- new --yes
invoke_check -- doctor

PREVIEW="$WORK/preview"
invoke_check -- new "$PREVIEW" --yes --no-local --dry-run
[[ ! -e "$PREVIEW" ]] && assert_true 1 "preview clean" || assert_true 0 "New dry run created a directory"

# 2. Create project with spaces in path and configure local toolchain.
invoke_check -- new "$PROJECT" --name sample --yes --tests --standard 20 --git \
    --header-extension hpp --source-extension cpp --no-local
[[ -d "$PROJECT/.git" ]] && assert_true 1 "git init" || assert_true 0 "new --git did not initialize a repository"
if [[ -n "$TOOLCHAIN_ID" ]]; then
    invoke_check -- local "$PROJECT" --yes --toolchain "$TOOLCHAIN_ID" --vcpkg-root "$VCPKG_ROOT_ABS"
else
    invoke_check -- local "$PROJECT" --yes --vcpkg-root "$VCPKG_ROOT_ABS"
fi

invoke_check -- show "$PROJECT"
invoke_check -- tree "$PROJECT"
invoke_check -- tree "$PROJECT" --json
assert_true "$(json_eval "$LAST_OUT" "1 if len(data['targets']) == 3 else 0")" "Initial target graph differs"

for kind in target kit class file test; do
    invoke_check -- list "$kind" -C "$PROJECT"
done

check_unchanged --error "new or empty" -- new "$PROJECT" --yes --no-local
check_unchanged -- set "$PROJECT" standard 20 --dry-run
check_unchanged --error "Standard" -- set "$PROJECT" standard 99
check_unchanged --error "Version" -- set "$PROJECT" version bad
check_unchanged --error "baseline" -- set "$PROJECT" baseline bad
check_unchanged --input $'1\n\n\ny\n' -- edit "$PROJECT" --dry-run
check_unchanged --error "cancelled" --input "" -- edit "$PROJECT"
invoke_check --input $'1\n\n\ny\n' -- edit "$PROJECT"

invoke_check -- set "$PROJECT" name renamed
invoke_check -- set "$PROJECT" version 1.2.3
invoke_check -- set "$PROJECT" standard 17
invoke_check -- set "$PROJECT" standard 20
invoke_check -- set "$PROJECT" library-type SHARED
invoke_check -- set "$PROJECT" libraryType STATIC
invoke_check -- set "$PROJECT" apps sample,secondary
invoke_check -- set "$PROJECT" apps sample
invoke_check -- set "$PROJECT" tests false
check_unchanged --error "Tests are disabled" -- test "$PROJECT"
invoke_check -- set "$PROJECT" tests true

# 3. Structure commands: targets, kits, classes, files.
check_unchanged -- add target preview -C "$PROJECT" --yes --dry-run
invoke_check -- add target net -C "$PROJECT" --type SHARED --yes
invoke_check -- add target worker -C "$PROJECT" --type EXECUTABLE --yes
invoke_check -- add kit http -C "$PROJECT" --target net --visibility public --yes
invoke_check -- add kit cache -C "$PROJECT" --target net --yes
[[ -f "$PROJECT/libraries/net/src/http/kit.cpp" ]] && assert_true 1 "kit cpp" || assert_true 0 "Ordinary kit omitted implementation"

invoke_check --input $'\ny\n' -- add kit exegeneric -C "$PROJECT" --target sample --depends -
assert_true "$([[ "$(regex_match "$LAST_OUT" "Visibility")" == "0" ]] && echo 1 || echo 0)" "EXE kit asked for visibility"
[[ ! -f "$PROJECT/apps/sample/src/exegeneric/kit.cpp" ]] && assert_true 1 "template kit header-only" || assert_true 0 "Template kit has implementation"
check_unchanged --error "must be internal" -- edit kit exegeneric -C "$PROJECT" --visibility public --yes
invoke_check -- remove kit exegeneric -C "$PROJECT" --yes

invoke_check -- add class Request -C "$PROJECT" --kit http --yes
invoke_check -- add class Cache -C "$PROJECT" --kit cache --template --yes
invoke_check --input $'\n\n\ny\n\n\n' -- add class Box -C "$PROJECT"
[[ ! -f "$PROJECT/src/box.cpp" ]] && assert_true 1 "template class" || assert_true 0 "Template has a cpp"
check_unchanged --error "already exists" -- add class Request -C "$PROJECT" --kit http --yes
check_unchanged --error "Source path" -- add file ../outside.cpp -C "$PROJECT" --yes
check_unchanged --error "Reserved" -- add file src/con.cpp -C "$PROJECT" --yes
check_unchanged --error "Duplicate file" -- add file src/LIBRARY.cpp -C "$PROJECT" --yes
check_unchanged --error "visibility must match" -- add file libraries/net/src/cache/bad.hpp -C "$PROJECT" --kit cache --visibility public --yes
check_unchanged --error "Only library" -- edit target sample_core -C "$PROJECT" --links sample --yes
invoke_check -- edit target net -C "$PROJECT" --links sample_core --scope PRIVATE --yes
check_unchanged --error "cycle" -- edit target sample_core -C "$PROJECT" --links net --yes
invoke_check -- edit kit http -C "$PROJECT" --depends cache --yes
check_unchanged --error "cycle" -- edit kit cache -C "$PROJECT" --depends http --yes
invoke_check -- add kit client -C "$PROJECT" --target sample --depends http --yes
check_unchanged --error "Internal kit" -- edit kit client -C "$PROJECT" --depends cache --yes
check_unchanged --error "still linked" -- remove target net -C "$PROJECT" --yes
check_unchanged --error "Unknown kit dependency" -- remove kit http -C "$PROJECT" --yes
check_unchanged --error "Cancelled" --input $'n\n' -- remove class Request -C "$PROJECT"
check_unchanged --error "remove class" -- remove file libraries/net/include/sample/net/http/request.hpp -C "$PROJECT" --yes

invoke_check -- edit kit cache -C "$PROJECT" --visibility public --yes
invoke_check -- edit kit cache -C "$PROJECT" --visibility internal --yes
invoke_check -- edit class Request -C "$PROJECT" --name HttpRequest --yes
invoke_check -- edit kit http -C "$PROJECT" --name transport --namespace sample::net::transport --yes
invoke_check -- edit target net -C "$PROJECT" --name network --yes
invoke_check -- edit target sample_core -C "$PROJECT" --name engine --yes
invoke_check -- edit file include/sample/library.hpp -C "$PROJECT" --name include/sample/greeting.hh --yes
invoke_check -- edit file src/library.cpp -C "$PROJECT" --name src/greeting.cc --yes

EXTRA="$PROJECT/src/existing.cpp"
ORIGINAL_EXTRA=$'// User source must survive registration.\nint existing() { return 7; }\n'
write_fixture "$EXTRA" "$ORIGINAL_EXTRA"
invoke_check -- add file src/existing.cpp -C "$PROJECT" --target engine --yes
[[ "$(cat "$EXTRA")" == "$(printf '%s' "$ORIGINAL_EXTRA")" ]] && assert_true 1 "existing preserved" || assert_true 0 "Registration replaced existing source"
check_unchanged --error "already exists" -- edit file src/greeting.cc -C "$PROJECT" --name src/existing.cpp --yes
check_unchanged --error "role" -- edit file src/existing.cpp -C "$PROJECT" --name src/existing.hpp --yes
invoke_check -- edit file src/existing.cpp -C "$PROJECT" --name src/renamed.cxx --yes
check_unchanged --error "still includes" -- remove file include/sample/greeting.hh -C "$PROJECT" --yes
invoke_check -- remove file src/renamed.cxx -C "$PROJECT" --yes
invoke_check -- add file pickable.cpp -C "$PROJECT" --target sample --yes
invoke_check -- edit file PICKABLE -C "$PROJECT" --name picked.cpp --yes
[[ -f "$PROJECT/apps/sample/src/picked.cpp" ]] && assert_true 1 "filename rename" || assert_true 0 "Filename-only rename changed directory"
check_unchanged --error "Ambiguous filename" -- edit file kit.hpp -C "$PROJECT" --name changed.hpp --yes
check_unchanged --error "Cancelled" --input $'q\n' -- edit file -C "$PROJECT"
invoke_check --input $'/picked\n1\ny\n' -- remove file -C "$PROJECT"
[[ ! -f "$PROJECT/apps/sample/src/picked.cpp" ]] && assert_true 1 "picker removed" || assert_true 0 "Picker removal missed selected file"

# 4. Interactive paging & recovery across targets, kits, classes, files.
PICKER_PROJECT="$WORK/interactive selections"
invoke_check -- new "$PICKER_PROJECT" --name browse --yes --no-local
for index in $(seq 1 14); do
    invoke_check -- add target "choice$index" -C "$PICKER_PROJECT" --yes
    invoke_check -- add kit "choice$index" -C "$PICKER_PROJECT" --target browse --yes
done
invoke_check --input $'/choice\nn\n13\n' -- edit target browse_core -C "$PICKER_PROJECT" \
    --name browse_core --namespace browse --type STATIC --links browse
assert_true "$(regex_match "$LAST_OUT" "Only library targets can be linked")" "Library retry failed"
assert_true "$(regex_match "$LAST_OUT" "page 2/2")" "Library paging failed"
invoke_check --input $'-\n' -- edit target choice13 -C "$PICKER_PROJECT" \
    --name choice13 --namespace browse::choice13 --type STATIC --links browse_core
assert_true "$(regex_match "$LAST_OUT" "Target dependency cycle")" "Cyclic links did not retry"
invoke_check -- edit kit choice1 -C "$PICKER_PROJECT" --depends choice2 --yes
invoke_check --input $'-\n' -- edit kit choice2 -C "$PICKER_PROJECT" \
    --name choice2 --namespace browse::choice2 --depends choice1
assert_true "$(regex_match "$LAST_OUT" "Kit dependency cycle")" "Cyclic kits did not retry"
invoke_check --input $'/missing\n/choice\nn\n999\n13\n' -- add file picked.cxx -C "$PICKER_PROJECT"
[[ -f "$PICKER_PROJECT/apps/browse/src/choice13/picked.cxx" ]] && assert_true 1 "paged kit picker" || assert_true 0 "Paged kit picker chose wrong owner"
invoke_check --input $'/choice\nn\n14\n' -- edit target -C "$PICKER_PROJECT" \
    --name selected --namespace browse::choice14 --type STATIC --links -
invoke_check -- add class Picked -C "$PICKER_PROJECT" --target browse --kit - --template --yes
invoke_check --input $'/picked\n1\n' -- edit class -C "$PICKER_PROJECT" --name Selected
[[ -f "$PICKER_PROJECT/apps/browse/src/selected.hxx" ]] && assert_true 1 "class picker" || assert_true 0 "Class picker rename was not persisted"

BEFORE_CANCEL="$(snapshot_dir "$PICKER_PROJECT")"
for kind in target kit class; do
    invoke_check --error "Cancelled" --input $'q\n' -- remove "$kind" -C "$PICKER_PROJECT"
    invoke_check --error "Input ended" --input "" -- edit "$kind" -C "$PICKER_PROJECT"
done
invoke_check --error "Cancelled" --input $'q\n' -- edit target browse_core -C "$PICKER_PROJECT" \
    --name browse_core --namespace browse --type STATIC --links browse
[[ "$(snapshot_dir "$PICKER_PROJECT")" == "$BEFORE_CANCEL" ]] && assert_true 1 "cancel clean" || assert_true 0 "Cancelled/EOF selections wrote project changes"

invoke_check -- list file -C "$PROJECT" --page-size 2
assert_true "$(python3 - "$LAST_OUT" <<'PY'
import re, sys
print(1 if len(re.findall(r"(?m)^  +[0-9]+  ", sys.argv[1])) == 2 else 0)
PY
)" "List ignored page size"
invoke_check -- list file -C "$PROJECT" --filter kit.hpp --json
assert_true "$(json_eval "$LAST_OUT" "1 if len(data) > 1 else 0")" "JSON search lost matching files"

invoke_check -- remove class Box -C "$PROJECT" --yes
invoke_check -- remove kit client -C "$PROJECT" --yes
invoke_check -- remove target worker -C "$PROJECT" --yes
invoke_check -- tree "$PROJECT" --files

# 5. Extension defaults (hxx/cxx) project + build/test.
DEFAULTS="$WORK/extension-defaults"
invoke_check -- new "$DEFAULTS" --name defaults --yes --tests --no-local
if [[ -n "$TOOLCHAIN_ID" ]]; then
    invoke_check -- local "$DEFAULTS" --yes --toolchain "$TOOLCHAIN_ID"
else
    invoke_check -- local "$DEFAULTS" --yes
fi
invoke_check -- add kit normal -C "$DEFAULTS" --target defaults_core --yes
invoke_check -- add kit generic -C "$DEFAULTS" --target defaults_core --template --yes
invoke_check -- add class Item -C "$DEFAULTS" --kit normal --yes
[[ -f "$DEFAULTS/include/defaults/library.hxx" ]] && assert_true 1 "default hxx" || assert_true 0 "Default header suffix is not hxx"
[[ -f "$DEFAULTS/src/normal/kit.cxx" ]] && assert_true 1 "default cxx" || assert_true 0 "Default kit implementation suffix is not cxx"
[[ -f "$DEFAULTS/src/normal/item.cxx" ]] && assert_true 1 "class inherits cxx" || assert_true 0 "Class did not inherit project suffixes"
[[ ! -f "$DEFAULTS/src/generic/kit.cxx" ]] && assert_true 1 "generic header-only" || assert_true 0 "Generic kit should be header-only"
invoke_check -- test "$DEFAULTS"
invoke_check --error "Unsupported sourceExtension" -- new "$WORK/invalid-suffix" --yes --no-local --source-extension txt

# 6. Dependency management: list, add, edit (interactive & CLI), remove, baseline, local.
invoke_check -- deps
invoke_check -- deps list -C "$PROJECT"
invoke_check -- deps list -C "$PROJECT" --json
check_unchanged --error "Use -C/--directory" -- deps add . -C "$PROJECT" --yes --no-install
check_unchanged -- deps add fmt -C "$PROJECT" --yes --dry-run
invoke_check -- deps add 'fmt[header-only]' -C "$PROJECT" --target sample --scope PUBLIC --no-default-features --yes --no-install
check_unchanged --error "already exists" -- deps add fmt -C "$PROJECT" --yes --no-install
invoke_check -- deps list -C "$PROJECT"
assert_true "$(regex_match "$LAST_OUT" 'fmt\[header-only\]')" "deps list ASCII graph missing fmt"
assert_true "$(regex_match "$LAST_OUT" 'target: sample')" "deps list ASCII graph missing target sample"
invoke_check -- deps edit fmt -C "$PROJECT" --add-kit transport --scope PUBLIC --yes --no-install
invoke_check --input $'1\nedit-visibility\nnetwork\nPRIVATE\nremove-link\nkit:transport\nsave\n' -- deps edit -C "$PROJECT" --no-install
assert_true "$(regex_match "$LAST_OUT" 'Dependencies \(1\)')" "Interactive deps edit graph header missing"
assert_true "$(regex_match "$LAST_OUT" 'kit: transport')" "Interactive deps edit graph kit missing"
check_unchanged --error "Cancelled" --input $'1\nremove-link\ntarget:sample\ncancel\n' -- deps edit -C "$PROJECT" --no-install
check_unchanged --error "Dependencies require" -- set "$PROJECT" vcpkg false
check_unchanged -- deps remove fmt -C "$PROJECT" --yes --dry-run
invoke_check -- deps remove fmt -C "$PROJECT" --yes --no-install
invoke_check -- deps add zlib -C "$PROJECT" --package ZLIB --targets ZLIB::ZLIB --mode MODULE --target engine --yes --no-install
invoke_check -- deps remove zlib -C "$PROJECT" --yes --no-install
invoke_check -- deps add custom-port -C "$PROJECT" --package - --yes --no-install
invoke_check -- deps remove custom-port -C "$PROJECT" --yes --no-install
check_unchanged --error "Unknown CMake mapping" -- deps add unknown-port -C "$PROJECT" --yes --no-install
check_unchanged --error "not found" -- deps remove absent -C "$PROJECT" --yes --no-install

check_unchanged -- baseline "$PROJECT" --dry-run
invoke_check -- baseline "$PROJECT"
assert_true "$(python3 - "$PROJECT/.cmint/project.json" <<'PY'
import json, re, sys
data = json.load(open(sys.argv[1], encoding="utf-8"))
print(1 if re.fullmatch(r"[0-9a-f]{40}", data.get("baseline", "")) else 0)
PY
)" "Baseline not persisted"
invoke_check -- set "$PROJECT" baseline -
invoke_check -- set "$PROJECT" vcpkg false
check_unchanged --error "Enable vcpkg" -- baseline "$PROJECT"

check_unchanged --error "Unknown toolchain" -- local "$PROJECT" --toolchain 999 --yes
check_unchanged -- local "$PROJECT" --build-type Release --dry-run
check_unchanged --error "Cancelled" --input $'q\n' -- local "$PROJECT"
invoke_check -- local "$PROJECT" --yes --build-type Debug --sanitizer none --lto off

# 7. Regeneration, damaged snapshots, symlink protection, lock contention.
CMAKE_FILE="$PROJECT/CMakeLists.txt"
VIEW_FILE="$PROJECT/.cmint/project.json"
STATE_FILE="$PROJECT/.cmint/state.json"
LOCAL_STATE_FILE="$PROJECT/.cmint/local-state.json"
BUSINESS="$PROJECT/src/greeting.cc"
BUSINESS_TEXT="$(cat "$BUSINESS")"$'\n// Preserved custom code.\n'
write_fixture "$BUSINESS" "$BUSINESS_TEXT"
write_fixture "$CMAKE_FILE" "broken generated cmake"
write_fixture "$VIEW_FILE" "broken generated json"
invoke_check -- show "$PROJECT"
invoke_check -- set "$PROJECT" version 1.2.4
assert_true "$(python3 - "$LAST_ERR" <<'PY'
import re, sys
print(1 if len(re.findall(r"Warning:", sys.argv[1])) == 1 else 0)
PY
)" "Expected a single overwrite warning"
[[ "$(cat "$BUSINESS")" == "$(printf '%s' "$BUSINESS_TEXT")" ]] && assert_true 1 "business preserved" || assert_true 0 "Regeneration damaged business source"
rm -f "$CMAKE_FILE"
invoke_check -- set "$PROJECT" version 1.2.5
[[ -f "$CMAKE_FILE" ]] && assert_true 1 "cmake regenerated" || assert_true 0 "Missing CMake not regenerated"

for path in "$STATE_FILE" "$LOCAL_STATE_FILE"; do
    saved="$(cat "$path")"
    write_fixture "$path" "{broken"
    check_unchanged --error "Invalid JSON" -- set "$PROJECT" version 9.9.9
    write_fixture "$path" "$saved"
done

SAVED_STATE="$(cat "$STATE_FILE")"
python3 - "$STATE_FILE" <<'PY'
import json, sys
p = sys.argv[1]
d = json.load(open(p, encoding="utf-8"))
d["schema"] = 999
json.dump(d, open(p, "w", encoding="utf-8"), indent=2)
PY
check_unchanged --error "Unsupported managed state schema" -- show "$PROJECT"
write_fixture "$STATE_FILE" "$SAVED_STATE"

python3 - "$STATE_FILE" <<'PY'
import json, sys
p = sys.argv[1]
d = json.load(open(p, encoding="utf-8"))
d["files"]["../escape.txt"] = "bad"
json.dump(d, open(p, "w", encoding="utf-8"), indent=2)
PY
check_unchanged --error "Unsafe managed path" -- set "$PROJECT" version 9.9.9
[[ ! -e "$WORK/escape.txt" ]] && assert_true 1 "no escape" || assert_true 0 "Path escaped project"
write_fixture "$STATE_FILE" "$SAVED_STATE"

python3 - "$STATE_FILE" <<'PY'
import json, sys
p = sys.argv[1]
d = json.load(open(p, encoding="utf-8"))
reg = json.loads(d["files"][".cmint/project.json"])
reg["schema"] = 1
d["files"][".cmint/project.json"] = json.dumps(reg, indent=2)
json.dump(d, open(p, "w", encoding="utf-8"), indent=2)
PY
check_unchanged --error "Unsupported project schema" -- show "$PROJECT"
rm -f "$STATE_FILE"
check_unchanged --error "Not a managed" -- set "$PROJECT" version 9.9.9
write_fixture "$STATE_FILE" "$SAVED_STATE"

OUTSIDE="$WORK/symlink-target"
mkdir -p "$OUTSIDE"
write_fixture "$OUTSIDE/sentinel.txt" "untouched"
ln -s "$OUTSIDE" "$PROJECT/src/redirect"
invoke_check --error "symlink/reparse" -- add file src/redirect/blocked.cpp -C "$PROJECT" --target engine --yes
[[ "$(cat "$OUTSIDE/sentinel.txt")" == "untouched" ]] && assert_true 1 "symlink untouched" || assert_true 0 "Symlink target changed"
[[ ! -e "$OUTSIDE/blocked.cpp" ]] && assert_true 1 "no write via symlink" || assert_true 0 "Wrote through symlink"
rm -f "$PROJECT/src/redirect"

LOCK_DIR="$PROJECT/.cmint/lock"
mkdir -p "$LOCK_DIR"
BEFORE_LOCK="$(snapshot_dir "$PROJECT")"
invoke_check --error "locked" -- set "$PROJECT" version 9.9.9
[[ "$(snapshot_dir "$PROJECT")" == "$BEFORE_LOCK" ]] && assert_true 1 "lock preserved state" || assert_true 0 "Contended operation changed files"
[[ -d "$LOCK_DIR" ]] && assert_true 1 "lock still held" || assert_true 0 "Contender removed the owner lock"
rmdir "$LOCK_DIR"

TMP_COUNT="$(find "$PROJECT" -name '*.tmp' -type f | wc -l | tr -d ' ')"
[[ "$TMP_COUNT" == "0" ]] && assert_true 1 "no tmp files" || assert_true 0 "Temporary write leaked"

SAVED_CMAKE="$(cat "$CMAKE_FILE")"
rm -f "$CMAKE_FILE"
mkdir -p "$CMAKE_FILE"
check_unchanged --error "not a regular file" -- set "$PROJECT" version 9.9.9
rmdir "$CMAKE_FILE"
write_fixture "$CMAKE_FILE" "$SAVED_CMAKE"

COLLISION="$PROJECT/.cmint/cmake/targets/collision.cmake"
write_fixture "$COLLISION" "# unowned"
check_unchanged --error "unowned" -- add target collision -C "$PROJECT" --yes
rm -f "$COLLISION"

rm -f "$BUSINESS"
invoke_check -- tree "$PROJECT" --files
check_unchanged --error "Registered source missing" -- set "$PROJECT" version 9.9.9
write_fixture "$BUSINESS" "$BUSINESS_TEXT"

FORMAT_STYLE="$PROJECT/.clang-format"
STYLE_TEXT="$(cat "$FORMAT_STYLE")"$'\n# User formatting preference\n'
write_fixture "$FORMAT_STYLE" "$STYLE_TEXT"
invoke_check -- set "$PROJECT" standard 20
[[ "$(cat "$FORMAT_STYLE")" == "$(printf '%s' "$STYLE_TEXT")" ]] && assert_true 1 "style preserved" || assert_true 0 "User style replaced"

# 8. Managed tests, test-only dependency isolation, real configure/build/test/run.
check_unchanged -- add test core-check -C "$PROJECT" --target engine --yes --dry-run
check_unchanged --error "Cancelled" --input $'q\n' -- add test -C "$PROJECT"
invoke_check -- add test core-check -C "$PROJECT" --target engine --yes
invoke_check -- add test app-check -C "$PROJECT" --target sample --yes
invoke_check -- add kit test-fixtures -C "$PROJECT" --target core-check --yes
invoke_check -- add file helper.cpp -C "$PROJECT" --target core-check --yes
invoke_check -- edit file tests/core-check/src/main.cpp -C "$PROJECT" --name checks.cpp --yes

ARG_CHECK=$'#include <string>\nint main(int argc, char** argv) {\n    const char* expected[] = {"hello world", "semi;colon", "${literal}", "quoted\\"value", "back\\\\slash", "", "\\nleading", "]=]"};\n    if (argc != 9) return 1;\n    for (int i = 1; i < argc; ++i)\n        if (std::string(argv[i]) != expected[i - 1]) return i + 1;\n    return 0;\n}\n'
write_fixture "$PROJECT/tests/core-check/src/checks.cpp" "$ARG_CHECK"
TEST_ARGS='["hello world","semi;colon","${literal}","quoted\"value","back\\slash","","\nleading","]=]"]'
invoke_check -- edit test core-check -C "$PROJECT" --name core-verify --args "$TEST_ARGS" --timeout 40 --yes
[[ "$(cat "$PROJECT/tests/core-verify/src/checks.cpp")" == "$(printf '%s' "$ARG_CHECK")" ]] && assert_true 1 "test rename kept source" || assert_true 0 "Test rename changed content"
[[ ! -f "$PROJECT/tests/core-check/src/checks.cpp" ]] && assert_true 1 "old test file gone" || assert_true 0 "Test rename left old source"

check_unchanged --error "manage a test runner" -- remove target core-verify -C "$PROJECT" --yes
check_unchanged --error "still has test" -- remove target sample -C "$PROJECT" --yes
check_unchanged --error "timeout" -- edit test core-verify -C "$PROJECT" --timeout 0 --yes
check_unchanged --error "string array" -- edit test core-verify -C "$PROJECT" --args '[false]' --yes
check_unchanged --error "duplicate test" -- edit test core-verify -C "$PROJECT" --name app-check --yes

invoke_check -- list test -C "$PROJECT" --target engine --filter verify --json
assert_true "$(json_eval "$LAST_OUT" "1 if data[0]['runner'] == 'core-verify' else 0")" "Test list filters or runner differ"
invoke_check -- list test -C "$PROJECT" --page-size 1 --page 2
invoke_check -- edit test app-check -C "$PROJECT" --enabled false --yes
check_unchanged --error "No unique enabled test" -- test "$PROJECT" --name app-check --yes
invoke_check -- test "$PROJECT" --name core-verify --yes

invoke_check -- edit test core-verify -C "$PROJECT" --timeout 1 --yes
write_fixture "$PROJECT/tests/core-verify/src/checks.cpp" $'#include <chrono>\n#include <thread>\nint main() { std::this_thread::sleep_for(std::chrono::seconds(3)); }\n'
invoke_check --error "Timeout" -- test "$PROJECT" --name core-verify --yes
write_fixture "$PROJECT/tests/core-verify/src/checks.cpp" "$ARG_CHECK"
invoke_check -- edit test core-verify -C "$PROJECT" --timeout 40 --yes
invoke_check -- edit test app-check -C "$PROJECT" --enabled true --yes
invoke_check --input $'/app-check\n1\n' -- test "$PROJECT" --select

# Test-only vcpkg dependency (auto-installs and builds via deps add).
invoke_check -- deps add nlohmann-json -C "$PROJECT" --target core-verify --yes
invoke_check -- add file json_test.cpp -C "$PROJECT" --target core-verify --yes
write_fixture "$PROJECT/tests/core-verify/src/json_test.cpp" $'#include <nlohmann/json.hpp>\nint json_test() { return nlohmann::json::array().empty() ? 0 : 1; }\n'
invoke_check -- test "$PROJECT" --name core-verify --yes
assert_true "$([[ "$(regex_match "$(cat "$PROJECT/.cmint/cmake/PackageConfig.cmake.in")" 'find_dependency\(nlohmann_json')" == "0" ]] && echo 1 || echo 0)" "Test-only dependency leaked into installed library package"
invoke_check -- remove file tests/core-verify/src/json_test.cpp -C "$PROJECT" --yes
invoke_check -- deps remove nlohmann-json -C "$PROJECT" --yes
invoke_check -- set "$PROJECT" vcpkg false
invoke_check -- remove test core-verify -C "$PROJECT" --yes --dry-run
invoke_check -- remove test core-verify -C "$PROJECT" --yes
invoke_check -- remove test app-check -C "$PROJECT" --yes
[[ ! -f "$PROJECT/tests/core-verify/src/checks.cpp" ]] && assert_true 1 "test file removed" || assert_true 0 "Test removal left registered file"
assert_true "$(json_eval "$(cat "$PROJECT/.cmint/project.json")" "1 if len(data['testCases']) == 1 else 0")" "Test removal damaged initial smoke"

# 9. Configure, sync, build, run (including pass-through args), failure handling, format, lint, Release+LTO, clean.
invoke_check -- configure "$PROJECT"
invoke_check -- sync "$PROJECT"
assert_true "$(json_eval "$(cat "$PROJECT/compile_commands.json")" "1 if len(data) >= 5 else 0")" "Compilation database is incomplete"
invoke_check -- build "$PROJECT"
invoke_check -- test "$PROJECT"
invoke_check -- run -C "$PROJECT"
invoke_check -- run -C "$PROJECT" --no-build -- --help

# Upward root discovery from nested subdirectory without path flags.
invoke_check --cwd "$PROJECT/apps/sample/src" -- show
assert_true "$(regex_match "$LAST_OUT" '"name": "renamed"')" "Upward show from subdirectory failed"
invoke_check --cwd "$PROJECT/apps/sample/src" -- set version 1.2.6
invoke_check --cwd "$PROJECT/apps/sample/src" -- deps list

# Verify compiler launcher option (auto / off).
invoke_check -- local "$PROJECT" --yes --launcher auto
invoke_check -- local "$PROJECT" --yes --launcher off

# Verify clean (--dry-run and actual clean) followed by run rebuilding cleanly.
invoke_check -- clean -C "$PROJECT" --dry-run
[[ -d "$PROJECT/build" ]] && assert_true 1 "clean dry-run preserved build" || assert_true 0 "clean --dry-run removed build"
invoke_check -- clean -C "$PROJECT"
[[ ! -d "$PROJECT/build" && ! -f "$PROJECT/compile_commands.json" ]] && assert_true 1 "clean removed artifacts" || assert_true 0 "clean left build artifacts"
invoke_check -- run -C "$PROJECT"
[[ -f "$PROJECT/compile_commands.json" ]] && assert_true 1 "run reconfigured after clean" || assert_true 0 "run after clean did not regenerate compile_commands.json"

write_fixture "$BUSINESS" "${BUSINESS_TEXT}"$'\nthis is not valid C++;\n'
invoke_check --error "failed with exit code" -- build "$PROJECT"
write_fixture "$BUSINESS" "$BUSINESS_TEXT"

SMOKE="$PROJECT/tests/smoke.cpp"
SMOKE_TEXT="$(cat "$SMOKE")"
write_fixture "$SMOKE" $'int main() { return 1; }\n'
invoke_check --error "tests failed" -- test "$PROJECT"
write_fixture "$SMOKE" "$SMOKE_TEXT"
invoke_check -- test "$PROJECT"

invoke_check --error "clang-format failed" -- format "$PROJECT" --check
invoke_check -- format "$PROJECT"
invoke_check -- format "$PROJECT" --check
if [[ "$HAS_CLANG_TIDY" == "1" ]]; then
    invoke_check -- lint "$PROJECT"
else
    echo "SKIP: clang-tidy not found; skipping lint check"
fi
invoke_check -- local "$PROJECT" --yes --build-type Release --lto on
invoke_check -- test "$PROJECT"

# 10. Real vcpkg manifest installation via deps add (auto-install) + deps edit + compilation.
invoke_check -- deps add nlohmann-json -C "$PROJECT" --target engine --scope PUBLIC --yes
invoke_check -- baseline "$PROJECT"
invoke_check -- add file src/json_probe.cpp -C "$PROJECT" --target engine --yes
write_fixture "$PROJECT/src/json_probe.cpp" $'#include <nlohmann/json.hpp>\nint json_probe() { return nlohmann::json::array().empty() ? 0 : 1; }\n'
invoke_check -- test "$PROJECT"
invoke_check -- remove file src/json_probe.cpp -C "$PROJECT" --yes
invoke_check -- deps remove nlohmann-json -C "$PROJECT" --yes
invoke_check -- set "$PROJECT" vcpkg false
invoke_check -- set "$PROJECT" baseline -
invoke_check -- edit target sample -C "$PROJECT" --links engine --yes
invoke_check -- remove target network -C "$PROJECT" --yes
invoke_check -- test "$PROJECT"

# 11. Header referenced only by smoke test + compile_commands.json corruption guard.
invoke_check -- add file include/sample/only_test.hpp -C "$PROJECT" --target engine --visibility public --yes
write_fixture "$SMOKE" $'#include <sample/only_test.hpp>\n'"$SMOKE_TEXT"
check_unchanged --error "still includes" -- remove file include/sample/only_test.hpp -C "$PROJECT" --yes
write_fixture "$SMOKE" "$SMOKE_TEXT"
invoke_check -- remove file include/sample/only_test.hpp -C "$PROJECT" --yes

DATABASE_PATH="$PROJECT/build/local/compile_commands.json"
SAVED_DB="$(cat "$DATABASE_PATH")"
ROOT_DB="$(cat "$PROJECT/compile_commands.json")"
for invalid in '{broken' '[]' '{}' '[{}]'; do
    write_fixture "$DATABASE_PATH" "$invalid"
    invoke_check --error "Invalid JSON|invalid compile database" -- sync "$PROJECT"
    [[ "$(cat "$PROJECT/compile_commands.json")" == "$ROOT_DB" ]] && assert_true 1 "root db preserved" || assert_true 0 "Bad database replaced good root copy"
done
write_fixture "$DATABASE_PATH" "$SAVED_DB"
invoke_check -- sync "$PROJECT"
invoke_check -- test "$PROJECT"

# 11b. INTERFACE target, defines, system-libs, warnings-as-errors, status --sync, and install.
invoke_check -- add target hdrlib -C "$PROJECT" --type INTERFACE --defines HDR_MAGIC=41 --system-libs unix:m --yes
invoke_check -- edit target hdrlib -C "$PROJECT" --add-define HDR_MAGIC=42,HDR_TEMP=1 --yes
invoke_check -- edit target hdrlib -C "$PROJECT" --remove-define HDR_TEMP --yes
check_unchanged --error "Define not found" -- edit target hdrlib -C "$PROJECT" --remove-define ABSENT_MACRO --yes
invoke_check -- edit target sample -C "$PROJECT" --links engine,hdrlib --warnings-as-errors true --yes
write_fixture "$PROJECT/apps/sample/src/ide_created.cpp" $'#include <sample/hdrlib/library.hpp>\n#if HDR_MAGIC != 42\n#error "HDR_MAGIC define not propagated"\n#endif\nint ide_created() { sample::hdrlib::initialize(); return 0; }\n'
invoke_check -- status -C "$PROJECT" --json
assert_true "$(regex_match "$LAST_OUT" 'ide_created\.cpp')" "status --json missed untracked IDE file"
invoke_check -- status -C "$PROJECT" --sync --dry-run --yes
invoke_check -- status -C "$PROJECT" --sync --yes
invoke_check -- status -C "$PROJECT"
invoke_check -- build "$PROJECT"
invoke_check -- install -C "$PROJECT" --prefix "$WORK/sdk-out"
[[ -f "$WORK/sdk-out/include/sample/hdrlib/library.hpp" ]] && assert_true 1 "installed INTERFACE header" || assert_true 0 "install missed INTERFACE target header"
[[ -f "$WORK/sdk-out/bin/sample" ]] && assert_true 1 "installed executable" || assert_true 0 "install missed executable"
rm -f "$PROJECT/apps/sample/src/ide_created.cpp"
invoke_check -- status -C "$PROJECT" --sync --yes
invoke_check -- edit target sample -C "$PROJECT" --links engine --warnings-as-errors false --yes
invoke_check -- remove target hdrlib -C "$PROJECT" --yes

# Focused UML tree (--target / --kit / --file) and overflow dump prompt.
invoke_check -- tree "$PROJECT" --target engine
assert_true "$(regex_match "$LAST_OUT" 'Focus: target: engine')" "tree --target focus header missing"
invoke_check -- tree "$PROJECT" --file main.cpp
assert_true "$(regex_match "$LAST_OUT" '<<FILE>> apps/sample/src/main\.cpp')" "tree --file box missing"
invoke_check --cwd "$WORK" --input $'2\n\n' -- tree "$PROJECT" --target engine --max-lines 5
[[ -f "$WORK/engine-depmap.txt" ]] && assert_true 1 "default depmap dumped" || assert_true 0 "tree overflow default dump missing"
invoke_check -- tree "$PROJECT" --target engine -o "$WORK/explicit-depmap.txt"
[[ -f "$WORK/explicit-depmap.txt" ]] && assert_true 1 "explicit depmap dumped" || assert_true 0 "tree -o dump missing"

# 12. Verify every discovered leaf command succeeded at least once.
python3 - "$LEAF_COMMANDS_FILE" "$RECORDS_FILE" "$CLI" "$HAS_CLANG_TIDY" <<'PY'
import json, sys
leaf_file, records_file, cli, has_tidy = sys.argv[1:5]
leaves = [line.strip() for line in open(leaf_file, encoding="utf-8") if line.strip()]
records = [json.loads(line) for line in open(records_file, encoding="utf-8") if line.strip()]
for leaf in leaves:
    if leaf == "lint" and has_tidy != "1":
        continue
    covered = [
        r for r in records
        if r["executable"] == cli and r["exit"] == 0 and "--help" not in r["arguments"]
        and (" ".join(r["arguments"]) == leaf or " ".join(r["arguments"]).startswith(leaf + " "))
    ]
    if not covered:
        print(f"ASSERTION FAILED: Missing successful command scenario: {leaf}", file=sys.stderr)
        sys.exit(1)
PY
ASSERTIONS=$((ASSERTIONS + 1))

COMPLETED=1
echo "COMPLETE: $CHECKS process checks; $ASSERTIONS assertions."
