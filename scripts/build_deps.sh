#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

TSAN_MODE=0
PREFIX=""
BUILD_DIR=""
EXTRA_CMAKE_ARGS=()

usage() {
    cat <<'EOF'
Usage: scripts/build_deps.sh [--tsan] [--prefix <dir>] [--build-dir <dir>] [-- <extra cmake args...>]

Builds and installs checked-in vendored dependencies (SDL3, SDL3_image, SDL3_mixer, Eigen3, oneTBB)
once into a reusable offline prefix for PLATFORMATOR_DEPS_PREFIX.

Options:
  --tsan              Build RelWithDebInfo with TBB_SANITIZE=thread (TBB_STRICT=OFF) into
                      build/deps-tsan by default, writing a .tsan marker file.
  --prefix <dir>      Install prefix (default: build/deps-release, or build/deps-tsan with --tsan).
  --build-dir <dir>   Temporary CMake build directory (default: auto-cleaned mktemp dir).
  -h, --help          Show this help message.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tsan)
            TSAN_MODE=1
            shift
            ;;
        --prefix)
            if [[ $# -lt 2 ]]; then
                echo "error: --prefix requires a directory argument" >&2
                exit 2
            fi
            PREFIX="$2"
            shift 2
            ;;
        --build-dir)
            if [[ $# -lt 2 ]]; then
                echo "error: --build-dir requires a directory argument" >&2
                exit 2
            fi
            BUILD_DIR="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            EXTRA_CMAKE_ARGS+=("$@")
            break
            ;;
        *)
            EXTRA_CMAKE_ARGS+=("$1")
            shift
            ;;
    esac
done

if [[ -z "${PREFIX}" ]]; then
    if [[ "${TSAN_MODE}" -eq 1 ]]; then
        PREFIX="${REPO_ROOT}/build/deps-tsan"
    else
        PREFIX="${REPO_ROOT}/build/deps-release"
    fi
fi

CLEANUP_BUILD_DIR=0
if [[ -z "${BUILD_DIR}" ]]; then
    BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/platformator-deps-build.XXXXXX")"
    CLEANUP_BUILD_DIR=1
    trap 'if [[ "${CLEANUP_BUILD_DIR}" -eq 1 ]]; then rm -rf "${BUILD_DIR}"; fi' EXIT
fi

CMAKE_ARGS=(
    -S "${REPO_ROOT}/cmake/deps"
    -B "${BUILD_DIR}"
    -DCMAKE_INSTALL_PREFIX="${PREFIX}"
    -DCMAKE_INSTALL_LIBDIR=lib
)

if command -v ninja >/dev/null 2>&1; then
    CMAKE_ARGS+=(-G Ninja)
fi

if [[ "${TSAN_MODE}" -eq 1 ]]; then
    CMAKE_ARGS+=(
        -DCMAKE_BUILD_TYPE=RelWithDebInfo
        -DPLATFORMATOR_DEPS_TSAN=ON
    )
else
    CMAKE_ARGS+=(
        -DCMAKE_BUILD_TYPE=Release
        -DPLATFORMATOR_DEPS_TSAN=OFF
    )
fi

if [[ ${#EXTRA_CMAKE_ARGS[@]} -gt 0 ]]; then
    CMAKE_ARGS+=("${EXTRA_CMAKE_ARGS[@]}")
fi

echo "[build_deps] Configuring vendored dependencies (tsan=${TSAN_MODE}) -> ${PREFIX}"
cmake "${CMAKE_ARGS[@]}"

echo "[build_deps] Building and installing..."
cmake --build "${BUILD_DIR}" --parallel
cmake --install "${BUILD_DIR}"

if [[ "${TSAN_MODE}" -eq 1 ]]; then
    printf 'tsan\n' > "${PREFIX}/.tsan"
else
    rm -f "${PREFIX}/.tsan"
fi

echo "[build_deps] Done. Pass -DPLATFORMATOR_DEPS_PREFIX=${PREFIX} to CMake."
