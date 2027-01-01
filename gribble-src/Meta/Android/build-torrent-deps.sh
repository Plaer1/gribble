#!/usr/bin/env bash
# Run before Gradle, and after changing the NDK or vcpkg ports.
# export ANDROID_HOME=/path/to/sdk VCPKG_ROOT=/path/to/bootstrapped/vcpkg
# bash build-torrent-deps.sh [output-root]
# For a custom root, pass -Pgribble.torrentDeps=<output-root>/installed/arm64-android to Gradle.
set -euo pipefail
root=$(cd "$(dirname "$0")" && pwd)
manifest="$root/torrent-deps"
out=${1:-"$root/../../Build/torrent-deps"}
mkdir -p "$out"
out=$(cd "$out" && pwd)

ndk_version=${ANDROID_NDK_VERSION:-$(sed -n 's/^gribble.ndkVersion=//p' "$root/app/gradle.properties")}
export ANDROID_NDK_HOME=${ANDROID_NDK_HOME:-"${ANDROID_HOME:?Set ANDROID_HOME or ANDROID_NDK_HOME}/ndk/$ndk_version"}
export VCPKG_ROOT=${VCPKG_ROOT:-"$root/../../Build/vcpkg-release"}
if [[ ! -x "$VCPKG_ROOT/vcpkg" || ! -f "$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" ]]; then
    echo "Set VCPKG_ROOT to a bootstrapped vcpkg checkout and install Android NDK $ndk_version." >&2
    exit 1
fi
export VCPKG_MAX_CONCURRENCY=${VCPKG_MAX_CONCURRENCY:-3}
export VCPKG_DISABLE_METRICS=1
"$VCPKG_ROOT/vcpkg" install --triplet=arm64-android \
    --overlay-triplets="$manifest" --x-manifest-root="$manifest" \
    --x-install-root="$out/installed" --x-buildtrees-root="$out/buildtrees" \
    --x-packages-root="$out/packages"

# Package the redistribution notices with the same Android assets as the browser.
prefix="$out/installed/arm64-android"
notices="$prefix/gribble-torrent-licenses"
mkdir -p "$notices"
export LC_ALL=C
for license in "$prefix"/share/*/copyright; do
    package=${license%/copyright}
    printf '\n--- %s ---\n' "${package##*/}"
    cat "$license"
done >"$out/notices.tmp"
mv "$out/notices.tmp" "$notices/THIRD-PARTY-TORRENT.txt"
