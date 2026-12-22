#!/usr/bin/env bash
# build-android.sh — host-side driver for the Gribble Android bring-up.
#
# Quiet, no missing info: every command is printed, every missing tool is named,
# and stages that are not implemented yet say so instead of failing silently.
#
# Usage:
#   ./build-android.sh deps     # vcpkg cross-build of gribble-src/vcpkg.json
#   ./build-android.sh cmake    # configure Build/android-renderer with the NDK toolchain
#   ./build-android.sh ninja    # build native targets
#   ./build-android.sh integrated  # browser with Gribble settings and native tab
#   ./build-android.sh apk      # Gradle WebView preview
#   ./build-android.sh status   # print toolchain / env status
#   ./build-android.sh all      # deps -> cmake -> ninja

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"   # gribble-src
BUILD_DIR="$SRC_DIR/Build/android-renderer"
VCPKG_BUILD_DIR="$SRC_DIR/Build/vcpkg-android"
TRIPLET_RELEASE="arm64-android-dynamic"
API_LEVEL="${ANDROID_API_LEVEL:-35}"
NDK_VERSION_PIN="27.2.12479018"

C_RESET=$'\033[0m'; C_BOLD=$'\033[1m'; C_RED=$'\033[31m'
C_GREEN=$'\033[32m'; C_YELLOW=$'\033[33m'; C_BLUE=$'\033[34m'

banner() { printf '\n%s═══ %s ═══%s\n' "$C_BOLD$C_BLUE" "$1" "$C_RESET"; }
ok()     { printf '%s✓%s %s\n' "$C_GREEN" "$C_RESET" "$*"; }
warn()   { printf '%s!%s %s\n' "$C_YELLOW" "$C_RESET" "$*"; }
err()    { printf '%s✗%s %s\n' "$C_RED" "$C_RESET" "$*" >&2; }
show()   { printf '  $ %s\n' "$*"; }

die() { err "$*"; exit 1; }

detect_ndk() {
  if [[ -n "${ANDROID_NDK_HOME:-}" && -d "$ANDROID_NDK_HOME" ]]; then
    echo "$ANDROID_NDK_HOME"; return
  fi
  if [[ -n "${ANDROID_NDK_ROOT:-}" && -d "$ANDROID_NDK_ROOT" ]]; then
    echo "$ANDROID_NDK_ROOT"; return
  fi
  local sdk="${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}"
  if [[ -d "$sdk/ndk/$NDK_VERSION_PIN" ]]; then
    echo "$sdk/ndk/$NDK_VERSION_PIN"; return
  fi
  local newest
  newest="$(ls -1 "$sdk/ndk" 2>/dev/null | sort -V | tail -1 || true)"
  if [[ -n "$newest" && -d "$sdk/ndk/$newest" ]]; then
    echo "$sdk/ndk/$newest"; return
  fi
  echo ""
}

detect_vcpkg() {
  if [[ -n "${VCPKG_ROOT:-}" && -x "$VCPKG_ROOT/vcpkg" ]]; then
    echo "$VCPKG_ROOT/vcpkg"; return
  fi
  if [[ -x "$SRC_DIR/Build/vcpkg/vcpkg" ]]; then
    echo "$SRC_DIR/Build/vcpkg/vcpkg"; return
  fi
  # ladybird.py bootstraps vcpkg under the preset dir; pick the android one if present
  if [[ -x "$VCPKG_BUILD_DIR/vcpkg" ]]; then
    echo "$VCPKG_BUILD_DIR/vcpkg"; return
  fi
  echo ""
}

print_status() {
  banner "Android toolchain status"
  printf '  SRC_DIR         %s\n' "$SRC_DIR"
  printf '  BUILD_DIR       %s\n' "$BUILD_DIR"
  printf '  ANDROID_SDK     %s\n' "${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}"
  printf '  NDK             %s\n' "$(detect_ndk || echo missing)"
  printf '  ANDROID_NDK_HOME%s\n' "${ANDROID_NDK_HOME:-<unset>}"
  printf '  JAVA_HOME       %s\n' "${JAVA_HOME:-<unset>}"
  printf '  vcpkg           %s\n' "$(detect_vcpkg || echo missing)"
  printf '  CMake           %s\n' "$(command -v cmake || echo missing)"
  printf '  Ninja           %s\n' "$(command -v ninja || echo missing)"
  printf '  Triplet (rel)   %s\n' "$TRIPLET_RELEASE"
  printf '  VCPKG_ANDROID_API %s\n' "$API_LEVEL"
  if [[ -f "$SRC_DIR/Meta/CMake/vcpkg/base-triplets/arm64-android.cmake" ]]; then
    ok "arm64-android triplet files present"
  else
    err "arm64-android triplet missing under Meta/CMake/vcpkg/"
  fi
}

require_ndk() {
  [[ "$API_LEVEL" == 35 ]] || die "The Android renderer triplet requires API 35. Unset ANDROID_API_LEVEL or set it to 35."
  local ndk
  ndk="$(detect_ndk)"
  [[ -n "$ndk" ]] || die "Android NDK not found. Run ../../install-mobile-deps.sh (step 7) and set ANDROID_NDK_HOME."
  export ANDROID_NDK_HOME="$ndk"
  ok "NDK: $ANDROID_NDK_HOME"
}

# --- stages -----------------------------------------------------------------

stage_deps() {
  banner "Stage: vcpkg dependencies ($TRIPLET_RELEASE)"
  require_ndk
  local vcpkg
  vcpkg="$(detect_vcpkg)"
  [[ -n "$vcpkg" ]] || die "Set VCPKG_ROOT to a bootstrapped vcpkg checkout."
  # Keep macOS host tools on the system compiler used by the cached build.
  if [[ "$(uname -s)" == Darwin ]]; then
    export PATH="$(printf '%s' "$PATH" | tr ':' '\n' | grep -v '/ccache/libexec$' | paste -sd: -)"
  fi
  python3 "$SCRIPT_DIR/renderer-manifest.py" "$VCPKG_BUILD_DIR/manifest" "$(dirname "$vcpkg")"
  # Meson supplies the target package directories through PKG_CONFIG_PATH.
  # Block pkg-config's fallback to Homebrew when an optional port is absent.
  export PKG_CONFIG_LIBDIR="$VCPKG_BUILD_DIR/empty-pkgconfig"
  mkdir -p "$PKG_CONFIG_LIBDIR"
  unset PKG_CONFIG_PATH
  export VCPKG_MAX_CONCURRENCY="${VCPKG_MAX_CONCURRENCY:-3}"
  local cmd=(
    "${vcpkg:-vcpkg}" install
    --triplet "$TRIPLET_RELEASE"
    --overlay-triplets="$SRC_DIR/Meta/CMake/vcpkg/release-triplets"
    --overlay-ports="$VCPKG_BUILD_DIR/manifest/ports"
    --overlay-ports="$SRC_DIR/Meta/CMake/vcpkg/overlay-ports"
    --x-manifest-root="$VCPKG_BUILD_DIR/manifest"
    --x-install-root="$VCPKG_BUILD_DIR/installed"
    --x-buildtrees-root="$VCPKG_BUILD_DIR/buildtrees"
    --x-packages-root="$VCPKG_BUILD_DIR/packages"
    --keep-going
    --clean-after-build
  )
  if [[ "${2:-}" == "--dry-run" ]]; then cmd+=(--dry-run); fi
  show "${cmd[*]}"
  "${cmd[@]}"
}

stage_cmake() {
  banner "Stage: CMake configure ($BUILD_DIR)"
  require_ndk
  local vcpkg
  vcpkg="$(detect_vcpkg)"
  [[ -n "$vcpkg" ]] || die "Set VCPKG_ROOT to a bootstrapped vcpkg checkout."
  local installed="$VCPKG_BUILD_DIR/installed/$TRIPLET_RELEASE"
  local toolchain="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake"
  export PKG_CONFIG_LIBDIR="$installed/lib/pkgconfig:$installed/share/pkgconfig"
  export PKG_CONFIG_PATH=""
  [[ -f "$toolchain" ]] || die "NDK CMake toolchain missing: $toolchain"

  local cmd=(
    cmake -S "$SRC_DIR" -B "$BUILD_DIR" -G Ninja
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_TOOLCHAIN_FILE="$(dirname "$vcpkg")/scripts/buildsystems/vcpkg.cmake"
    -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$toolchain"
    -DVCPKG_INSTALLED_DIR="$VCPKG_BUILD_DIR/installed"
    -DVCPKG_MANIFEST_MODE=OFF
    -DENABLE_GUI_TARGETS=ON
    -DRUST_TARGET_TRIPLE:STRING=aarch64-linux-android
    # Clang 18 in NDK r27 lacks __GCC_DESTRUCTIVE_SIZE. All processes must agree on audio ring layout.
    "-DCMAKE_CXX_FLAGS:STRING=-Wno-invalid-constexpr -DAK_SYSTEM_CACHE_ALIGNMENT_SIZE=64"
    -DENABLE_VAAPI=OFF
    -DLADYBIRD_ENABLE_CPPTRACE=OFF
    -DANDROID_ABI=arm64-v8a
    -DANDROID_PLATFORM="android-$API_LEVEL"
    -DANDROID_STL=c++_shared
    -DVCPKG_TARGET_TRIPLET="$TRIPLET_RELEASE"
    -DVCPKG_OVERLAY_TRIPLETS="$SRC_DIR/Meta/CMake/vcpkg/release-triplets"
    -DVCPKG_OVERLAY_PORTS="$SRC_DIR/Meta/CMake/vcpkg/overlay-ports"
  )
  show "${cmd[*]}"
  show "Use the integrated stage to package Gribble services."
  "${cmd[@]}"
}

stage_ninja() {
  banner "Stage: ninja build"
  [[ -d "$BUILD_DIR" ]] || die "No build dir at $BUILD_DIR — run 'cmake' first."
  show "cmake --build $BUILD_DIR"
  cmake --build "$BUILD_DIR"
}

stage_integrated() (
  banner "Integrated Gribble browser"
  [[ -f "$BUILD_DIR/CMakeCache.txt" ]] || die "Run the deps and cmake stages first."
  local targets=(Hub WebContent RequestServer ImageDecoder Compositor SystemProbe MediaServer AudioServer VideoDecoderServer)
  local services=(ladybird-hub ladybird-render ladybird-net ladybird-image ladybird-gpu ladybird-probe ladybird-media ladybird-audio ladybird-video)
  local runtime
  show "cmake --build $BUILD_DIR --target ${targets[*]}"
  cmake --build "$BUILD_DIR" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-3}" --target "${targets[@]}"
  show "python3 stage-runtime.py ${services[*]}"
  runtime=$(python3 "$SCRIPT_DIR/stage-runtime.py" "${services[@]}")
  [[ "$runtime" == "$SRC_DIR"/Build/android-runtime-* && -d "$runtime/bin" ]] || die "Invalid staged runtime"
  trap 'rm -rf -- "$runtime"' EXIT
  cd "$SCRIPT_DIR/app"
  show "./gradlew -Pgribble.runtime=$runtime assembleDebug assembleDebugAndroidTest"
  ./gradlew "-Pgribble.runtime=$runtime" assembleDebug assembleDebugAndroidTest "$@"
)

stage_apk() {
  banner "Stage: Gradle APK"
  local app="$SCRIPT_DIR/app"
  [[ -f "$app/settings.gradle.kts" ]] || die "Gradle project missing at $app."
  [[ -x "$app/gradlew" ]] || die "Gradle wrapper missing or not executable at $app/gradlew."
  show "Building the WebView preview with Gribble's native filtering and appearance libraries."
  show "(cd $app && ./gradlew assembleDebug)"
  (cd "$app" && ./gradlew assembleDebug)
}

# --- main -------------------------------------------------------------------

cmd="${1:-status}"
case "$cmd" in
  status) print_status ;;
  deps)   stage_deps "$@" ;;
  cmake)  stage_cmake ;;
  ninja)  stage_ninja ;;
  integrated) shift; stage_integrated "$@" ;;
  apk)    stage_apk ;;
  all)    stage_deps; stage_cmake; stage_ninja ;;
  *)
    err "Unknown stage: $cmd"
    echo "Usage: $0 {status|deps|cmake|ninja|integrated|apk|all}"
    exit 2
    ;;
esac

banner "Done: $cmd"
