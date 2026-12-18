#!/usr/bin/env sh
set -eu

say() {
    printf '%s\n' "$*"
}

err() {
    printf 'Error: %s\n' "$*" >&2
    exit 1
}

need_cmd() {
    command -v "$1" >/dev/null 2>&1 || err "Required command not found: $1"
}

REPO="${CMINT_REPO:-jacshuo/cmint}"
if [ -n "${CMINT_INSTALL_DIR:-}" ]; then
    INSTALL_DIR="$CMINT_INSTALL_DIR"
elif [ -n "${HOME:-}" ]; then
    INSTALL_DIR="$HOME/.local/bin"
else
    err "HOME is not set; specify CMINT_INSTALL_DIR explicitly"
fi
case "$INSTALL_DIR" in
    "~")
        [ -n "${HOME:-}" ] || err "HOME is not set; cannot expand ~"
        INSTALL_DIR="$HOME"
        ;;
    "~/"*)
        [ -n "${HOME:-}" ] || err "HOME is not set; cannot expand ~/"
        INSTALL_DIR="$HOME/${INSTALL_DIR#~/}"
        ;;
esac
case "$INSTALL_DIR" in
    /*) ;;
    *) INSTALL_DIR="$(pwd)/$INSTALL_DIR" ;;
esac
while [ "$INSTALL_DIR" != "/" ] && [ "${INSTALL_DIR%/}" != "$INSTALL_DIR" ]; do
    INSTALL_DIR="${INSTALL_DIR%/}"
done
REQUESTED_VERSION="${CMINT_VERSION:-}"
CUSTOM_BASE_URL="${CMINT_BASE_URL:-}"

validate_inputs() {
    printf '%s\n' "$REPO" | awk '/^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+$/ { ok = 1 } END { exit(ok ? 0 : 1) }' \
        || err "Invalid CMINT_REPO '$REPO' (expected owner/repo)"
    if [ -n "$CUSTOM_BASE_URL" ]; then
        printf '%s\n' "$CUSTOM_BASE_URL" | awk '/^(https:\/\/|http:\/\/(localhost|127\.0\.0\.1)(:[0-9]+)?(\/|$)|file:\/\/\/)/ { ok = 1 } END { exit(ok ? 0 : 1) }' \
            || err "Invalid CMINT_BASE_URL '$CUSTOM_BASE_URL'"
    fi
}

validate_version() {
    printf '%s\n' "$1" | awk '/^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$/ { ok = 1 } END { exit(ok ? 0 : 1) }' \
        || err "Invalid release version '$1' (expected major.minor.patch)"
}

detect_platform() {
    os="$(uname -s)"
    arch="$(uname -m)"
    case "$os" in
        Linux)  os_key="linux" ;;
        Darwin) os_key="macos" ;;
        *)      err "Unsupported OS: $os (use install.ps1 on Windows)" ;;
    esac
    case "$arch" in
        x86_64|amd64)   arch_key="x86_64" ;;
        arm64|aarch64)  arch_key="arm64" ;;
        *)              err "Unsupported CPU architecture: $arch" ;;
    esac
    if [ "$os_key" = "macos" ] && [ "$arch_key" = "x86_64" ]; then
        err "Prebuilt macOS binaries currently target Apple Silicon (macos-arm64). Please build from source."
    fi
    printf '%s-%s\n' "$os_key" "$arch_key"
}

resolve_version() {
    if [ -n "$REQUESTED_VERSION" ]; then
        ver="${REQUESTED_VERSION#v}"
        validate_version "$ver"
        printf '%s\n' "$ver"
        return
    fi
    latest_url="$(curl --proto '=https' --proto-redir '=https' --tlsv1.2 --connect-timeout 10 --max-time 30 -fsSIL -o /dev/null -w '%{url_effective}' "https://github.com/$REPO/releases/latest")" \
        || err "Failed to query latest release from https://github.com/$REPO/releases/latest"
    case "$latest_url" in
        */releases/tag/v*)
            ver="${latest_url##*/releases/tag/v}"
            ver="${ver%%[/?#]*}"
            validate_version "$ver"
            printf '%s\n' "$ver"
            ;;
        *)
            err "Could not resolve latest release tag from: $latest_url"
            ;;
    esac
}

verify_sha256() {
    archive_path="$1"
    archive_name="$2"
    sums_path="$3"

    expected="$(awk -v name="$archive_name" '
        {
            sub(/\r$/, "")
            fname = $2
            sub(/^\*/, "", fname)
            if (fname == name) {
                print tolower($1)
                exit
            }
        }
    ' "$sums_path")"
    [ -n "$expected" ] || err "Checksum entry not found for $archive_name in SHA256SUMS.txt"

    if command -v sha256sum >/dev/null 2>&1; then
        actual="$(sha256sum "$archive_path" | awk '{ print tolower($1) }')"
    elif command -v shasum >/dev/null 2>&1; then
        actual="$(shasum -a 256 "$archive_path" | awk '{ print tolower($1) }')"
    else
        err "Neither sha256sum nor shasum is available to verify download integrity"
    fi

    [ "$actual" = "$expected" ] || err "SHA-256 mismatch for $archive_name (expected $expected, got $actual)"
}

tmpdir=""
staging=""
cleanup() {
    rc=$?
    trap - EXIT
    if [ -n "$tmpdir" ] && [ -d "$tmpdir" ]; then
        rm -rf "$tmpdir" || true
    fi
    if [ -n "$staging" ] && [ -e "$staging" ]; then
        rm -f "$staging" || true
    fi
    exit "$rc"
}

main() {
    need_cmd curl
    need_cmd tar
    need_cmd awk
    need_cmd mktemp

    validate_inputs
    platform="$(detect_platform)"
    version="$(resolve_version)"
    tag="v$version"
    archive="cmint-${version}-${platform}.tar.gz"
    if [ -n "$CUSTOM_BASE_URL" ]; then
        base_url="${CUSTOM_BASE_URL%/}"
    else
        base_url="https://github.com/$REPO/releases/download/$tag"
    fi

    tmpdir="$(mktemp -d)"
    trap cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM

    say "Downloading cmint $tag ($platform)..."
    case "$base_url" in
        https://*)
            curl --proto '=https' --proto-redir '=https' --tlsv1.2 --connect-timeout 10 --max-time 120 -fsSL "$base_url/$archive" -o "$tmpdir/$archive" \
                || err "Failed to download $base_url/$archive"
            curl --proto '=https' --proto-redir '=https' --tlsv1.2 --connect-timeout 10 --max-time 30 -fsSL "$base_url/SHA256SUMS.txt" -o "$tmpdir/SHA256SUMS.txt" \
                || err "Failed to download $base_url/SHA256SUMS.txt"
            ;;
        *)
            curl --connect-timeout 10 --max-time 120 -fsSL "$base_url/$archive" -o "$tmpdir/$archive" \
                || err "Failed to download $base_url/$archive"
            curl --connect-timeout 10 --max-time 30 -fsSL "$base_url/SHA256SUMS.txt" -o "$tmpdir/SHA256SUMS.txt" \
                || err "Failed to download $base_url/SHA256SUMS.txt"
            ;;
    esac

    verify_sha256 "$tmpdir/$archive" "$archive" "$tmpdir/SHA256SUMS.txt"

    tar -xzf "$tmpdir/$archive" -C "$tmpdir"
    [ -f "$tmpdir/bin/cmint" ] || err "Archive did not contain bin/cmint"

    mkdir -p "$INSTALL_DIR"
    # Stage onto a fresh unpredictable inode and atomically rename: avoids symlink races,
    # macOS arm64 csblob SIGKILL (137), and Linux ETXTBSY when replacing an existing binary.
    staging="$(mktemp "$INSTALL_DIR/.cmint.new.XXXXXX")"
    cp "$tmpdir/bin/cmint" "$staging"
    chmod 755 "$staging"
    installed_version="$("$staging" --version)" \
        || err "Staged binary failed executable verification before replacing $INSTALL_DIR/cmint"
    [ -n "$installed_version" ] || err "Installed binary verification returned empty version"
    mv -f "$staging" "$INSTALL_DIR/cmint"
    staging=""

    say "Installed $installed_version to $INSTALL_DIR/cmint"

    case ":${PATH:-}:" in
        *":${INSTALL_DIR}:"*) ;;
        *)
            say ""
            say "Add cmint to your PATH:"
            say "  export PATH=\"$INSTALL_DIR:\$PATH\""
            ;;
    esac
}

main "$@"
exit 0
