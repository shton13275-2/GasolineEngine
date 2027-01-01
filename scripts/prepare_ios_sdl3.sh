#!/usr/bin/env bash
set -euo pipefail

# The cache contains only the installed Release/device dependency, not build trees.
readonly revision=877399b2b2cf21e67554ed9046410f268ce1d1b2
readonly tag=release-3.2.10
readonly prefix="${RUNNER_TEMP:?RUNNER_TEMP is required}/gasoline-sdl3-ios"
readonly package="$prefix/lib/cmake/SDL3"

fingerprint() {
    {
        printf "%s\n" "$revision" "iphoneos arm64 15.0 Release Ninja" "${ImageOS:-}" "${ImageVersion:-}"
        xcodebuild -version
        xcrun --sdk iphoneos --show-sdk-path
        xcrun --sdk iphoneos --show-sdk-version
        xcrun --sdk iphoneos clang --version
        sw_vers
        uname -m
        cmake --version
        ninja --version
        shasum -a 256 "$0"
    } | shasum -a 256 | cut -d " " -f 1
}

verify() {
    test -s "$prefix/lib/libSDL3.a"
    test -s "$prefix/include/SDL3/SDL.h"
    test -s "$package/SDL3Config.cmake"
    test -s "$package/SDL3ConfigVersion.cmake"
    test -s "$package/SDL3staticTargets-release.cmake"
    test "$(cat "$prefix/.gasoline-fingerprint")" = "$(fingerprint)"
    (cd "$prefix" && shasum -a 256 -c .gasoline-checksums >/dev/null)
    xcrun lipo "$prefix/lib/libSDL3.a" -verify_arch arm64
}

build() {
    # Never reuse a source or CMake build directory across runner jobs.
    test ! -e "$prefix"
    work="$(mktemp -d "$RUNNER_TEMP/gasoline-sdl3-build.XXXXXX")"
    trap 'rm -rf "$work"' EXIT
    git clone --depth 1 --branch "$tag" https://github.com/libsdl-org/SDL.git "$work/source"
    test "$(git -C "$work/source" rev-parse HEAD)" = "$revision"
    time cmake -S "$work/source" -B "$work/build" -G Ninja \
        -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
        -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DSDL_INSTALL=ON -DSDL_INSTALL_CPACK=OFF \
        -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF \
        -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
    config="$work/build/include-config-release/build_config/SDL_build_config.h"
    # Keep the existing UIKit and Metal rendering backends enabled.
    for feature in SDL_VIDEO_DRIVER_UIKIT SDL_GPU_METAL SDL_VIDEO_RENDER_METAL; do
        grep -Eq "^#define[[:space:]]+$feature[[:space:]]+1([[:space:]]|$)" "$config"
    done
    time cmake --build "$work/build" --parallel
    cmake --install "$work/build"
    fingerprint > "$prefix/.gasoline-fingerprint"
    (cd "$prefix" && find . -type f ! -name .gasoline-checksums -print | LC_ALL=C sort | while IFS= read -r file; do shasum -a 256 "$file"; done > .gasoline-checksums)
    verify
}

case "${1:-}" in
    fingerprint) fingerprint ;;
    build) build ;;
    verify) verify ;;
    *) echo "Usage: $0 {fingerprint|build|verify}" >&2; exit 2 ;;
esac
