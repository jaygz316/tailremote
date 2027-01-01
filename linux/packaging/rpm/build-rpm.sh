#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_DIR="$(cd "${SCRIPT_DIR}/../../.." && pwd)"
BINARY=""
VERSION=""
RELEASE="1"
ARCH=""
OUT_DIR="."

usage() {
    cat <<'EOF'
Usage: build-rpm.sh --binary <path> --version <ver> [--release <rel>] [--arch <x86_64|aarch64>] [--out-dir <dir>] [--source-dir <dir>]
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --binary)
            BINARY="${2:-}"
            shift 2
            ;;
        --version)
            VERSION="${2:-}"
            shift 2
            ;;
        --release)
            RELEASE="${2:-}"
            shift 2
            ;;
        --arch)
            ARCH="${2:-}"
            shift 2
            ;;
        --out-dir)
            OUT_DIR="${2:-}"
            shift 2
            ;;
        --source-dir)
            SOURCE_DIR="${2:-}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Error: unknown argument: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [[ -z "$BINARY" || ! -f "$BINARY" ]]; then
    echo "Error: --binary must point to an existing file." >&2
    exit 1
fi

VERSION="${VERSION#v}"
if [[ -z "$VERSION" || ! "$VERSION" =~ ^[0-9][A-Za-z0-9.+:~-]*$ ]]; then
    echo "Error: --version must be a valid version string (got '${VERSION}')." >&2
    exit 1
fi
# RPM forbids '-' in Version; '~' sorts prereleases before final releases.
RPM_VERSION="${VERSION//-/\~}"

if [[ -z "$RELEASE" || ! "$RELEASE" =~ ^[0-9A-Za-z._]+$ ]]; then
    echo "Error: --release must be a valid RPM release string (got '${RELEASE}')." >&2
    exit 1
fi

if [[ -z "$ARCH" ]]; then
    case "$(uname -m)" in
        x86_64|amd64) ARCH="x86_64" ;;
        aarch64|arm64) ARCH="aarch64" ;;
        *)
            echo "Error: unsupported host architecture: $(uname -m)" >&2
            exit 1
            ;;
    esac
fi

if [[ "$ARCH" != "x86_64" && "$ARCH" != "aarch64" ]]; then
    echo "Error: --arch must be 'x86_64' or 'aarch64' (got '${ARCH}')." >&2
    exit 1
fi

if ! command -v rpmbuild >/dev/null 2>&1; then
    echo "Error: rpmbuild is required." >&2
    exit 1
fi

if command -v ldd >/dev/null 2>&1; then
    LDD_OUT="$(ldd "$BINARY" 2>&1 || true)"
    if printf '%s\n' "$LDD_OUT" | grep -qiE 'libgtk|libgdk|libQt[0-9]|libwebkit'; then
        echo "Error: unexpected GUI toolkit dependency in ${BINARY}:" >&2
        printf '%s\n' "$LDD_OUT" >&2
        exit 1
    fi
fi

WORK_DIR="$(mktemp -d)"
STAGE_DIR="${WORK_DIR}/stage"
LICENSE_DIR="${WORK_DIR}/licenses"
RPM_TOPDIR="${WORK_DIR}/rpmbuild"
trap 'rm -rf "$WORK_DIR"' EXIT
mkdir -p "$STAGE_DIR" "$LICENSE_DIR" "$RPM_TOPDIR"/{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS}

install -Dm755 "$BINARY" "${STAGE_DIR}/usr/bin/tailremote"
if command -v strip >/dev/null 2>&1; then
    strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag \
        "${STAGE_DIR}/usr/bin/tailremote"
fi

install -Dm644 "${SOURCE_DIR}/linux/packaging/tailremote-host.service" \
    "${STAGE_DIR}/usr/lib/systemd/user/tailremote-host.service"
install -Dm644 "${SOURCE_DIR}/linux/packaging/rpm/tailremote.xml" \
    "${STAGE_DIR}/usr/lib/firewalld/services/tailremote.xml"
install -Dm755 "${SOURCE_DIR}/linux/packaging/waybar-tailremote.sh" \
    "${STAGE_DIR}/usr/share/tailremote/waybar-tailremote.sh"
install -Dm644 "${SOURCE_DIR}/linux/packaging/tailremote.desktop" \
    "${STAGE_DIR}/usr/share/applications/tailremote.desktop"

install -dm755 "${STAGE_DIR}/usr/share/tailremote/web"
cp -a "${SOURCE_DIR}/web/." "${STAGE_DIR}/usr/share/tailremote/web/"
python3 "${SOURCE_DIR}/scripts/minify-web.py" "${STAGE_DIR}/usr/share/tailremote/web"

install -dm755 "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps"
ln -s /usr/share/tailremote/web/icon.svg \
    "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps/tailremote.svg"

install -Dm644 "${SOURCE_DIR}/LICENSE" "${LICENSE_DIR}/LICENSE"
RPM_EXTRA_DEFINES=()
if [[ -f "${SOURCE_DIR}/THIRD_PARTY_LICENSES.md" ]]; then
    install -Dm644 "${SOURCE_DIR}/THIRD_PARTY_LICENSES.md" "${LICENSE_DIR}/THIRD_PARTY_LICENSES.md"
    RPM_EXTRA_DEFINES+=(--define "tr_has_third_party_licenses 1")
fi

SPEC_PATH="${SOURCE_DIR}/linux/packaging/rpm/tailremote.spec"
rpmbuild -bb \
    --target "${ARCH}-linux" \
    --define "_topdir ${RPM_TOPDIR}" \
    --define "dist %{nil}" \
    --define "tr_version ${RPM_VERSION}" \
    --define "tr_release ${RELEASE}" \
    --define "tr_arch ${ARCH}" \
    --define "tr_stage_dir ${STAGE_DIR}" \
    --define "tr_license_dir ${LICENSE_DIR}" \
    "${RPM_EXTRA_DEFINES[@]}" \
    "$SPEC_PATH"

BUILT_RPM="${RPM_TOPDIR}/RPMS/${ARCH}/tailremote-${RPM_VERSION}-${RELEASE}.${ARCH}.rpm"
if [[ ! -f "$BUILT_RPM" ]]; then
    echo "Error: expected built RPM at ${BUILT_RPM}" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"
RPM_PATH="${OUT_DIR}/tailremote-${RPM_VERSION}-${RELEASE}.${ARCH}.rpm"
cp -f "$BUILT_RPM" "$RPM_PATH"

RPM_BYTES="$(wc -c < "$RPM_PATH" | tr -d ' ')"
echo "Built ${RPM_PATH} (${RPM_BYTES} bytes)"
