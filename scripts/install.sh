#!/usr/bin/env sh
set -eu

REPO="${CMINT_REPO:-jacshuo/cmint}"
INSTALL_DIR="${CMINT_INSTALL_DIR:-$HOME/.local/bin}"
REQUESTED_VERSION="${CMINT_VERSION:-}"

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
        printf '%s\n' "${REQUESTED_VERSION#v}"
        return
    fi
    latest_url="$(curl -fsSIL -o /dev/null -w '%{url_effective}' "https://github.com/$REPO/releases/latest")" \
        || err "Failed to query latest release from https://github.com/$REPO/releases/latest"
    tag="${latest_url##*/}"
    case "$tag" in
        v*) printf '%s\n' "${tag#v}" ;;
        *)  err "Could not resolve latest release tag from: $latest_url" ;;
    esac
}

verify_sha256() {
    archive_path="$1"
    archive_name="$2"
    sums_path="$3"

    expected="$(awk -v name="$archive_name" '$2 == name { print $1 }' "$sums_path")"
    [ -n "$expected" ] || err "Checksum entry not found for $archive_name in SHA256SUMS.txt"

    if command -v sha256sum >/dev/null 2>&1; then
        actual="$(sha256sum "$archive_path" | awk '{ print $1 }')"
    elif command -v shasum >/dev/null 2>&1; then
        actual="$(shasum -a 256 "$archive_path" | awk '{ print $1 }')"
    else
        err "Neither sha256sum nor shasum is available to verify download integrity"
    fi

    [ "$actual" = "$expected" ] || err "SHA-256 mismatch for $archive_name (expected $expected, got $actual)"
}

main() {
    need_cmd curl
    need_cmd tar
    need_cmd awk

    platform="$(detect_platform)"
    version="$(resolve_version)"
    tag="v$version"
    archive="cmint-${version}-${platform}.tar.gz"
    base_url="https://github.com/$REPO/releases/download/$tag"

    tmpdir="$(mktemp -d)"
    staging="$INSTALL_DIR/.cmint.new.$$"
    trap 'rm -rf "$tmpdir" "$staging"' EXIT INT TERM

    say "Downloading cmint $tag ($platform)..."
    curl -fsSL "$base_url/$archive" -o "$tmpdir/$archive" \
        || err "Failed to download $base_url/$archive"
    curl -fsSL "$base_url/SHA256SUMS.txt" -o "$tmpdir/SHA256SUMS.txt" \
        || err "Failed to download $base_url/SHA256SUMS.txt"

    verify_sha256 "$tmpdir/$archive" "$archive" "$tmpdir/SHA256SUMS.txt"

    tar -xzf "$tmpdir/$archive" -C "$tmpdir"
    [ -f "$tmpdir/bin/cmint" ] || err "Archive did not contain bin/cmint"

    mkdir -p "$INSTALL_DIR"
    # Stage onto a fresh inode and atomically rename: avoids macOS arm64 csblob SIGKILL (137)
    # and Linux ETXTBSY when replacing an existing/running binary.
    cp "$tmpdir/bin/cmint" "$staging"
    chmod 755 "$staging"
    mv -f "$staging" "$INSTALL_DIR/cmint"

    installed_version="$("$INSTALL_DIR/cmint" --version)"
    say "Installed $installed_version to $INSTALL_DIR/cmint"

    case ":${PATH}:" in
        *":${INSTALL_DIR}:"*) ;;
        *)
            say ""
            say "Add cmint to your PATH:"
            say "  export PATH=\"$INSTALL_DIR:\$PATH\""
            ;;
    esac
}

main "$@"
