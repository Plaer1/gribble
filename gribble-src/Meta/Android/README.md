# Gribble Android preview

The Compose browser hosts Android System WebView for HTTPS pages. Rust LibFetch handles the network checks in filter.cpp. The APK includes starter rules, desktop list catalogs, local filter imports, automatic subscription updates, dynamic rules, packaged redirect resources, CSS, procedural filters and reviewed scriptlets. Android navigation and storage remain separate from desktop LibWebView. The older GribbleNative and jni_bridge sources are dormant experiments. No renderer stub is linked.

## Native download dependencies

Both Android browser builds use the shared DownThemAll planner and native BitTorrent engine. From Meta/Android, set ANDROID_HOME and VCPKG_ROOT to the SDK and a bootstrapped vcpkg checkout containing the manifest baseline. Run `bash build-torrent-deps.sh` before Gradle and after changing the NDK or dependency versions. It stages ARM64 static libraries and license notices under Build/torrent-deps. To stage elsewhere, pass an output directory and give Gradle `-Pgribble.torrentDeps=/absolute/output/installed/arm64-android`.

## Integrated browser

For desktop settings and the experimental Gribble tab, configure the native build as described below. From Meta/Android run `./build-android.sh integrated`. Pass `--offline` to reuse cached Gradle dependencies. This builds the browser and its instrumentation APK together. Ordinary tabs still use System WebView. The Gribble tab has temporary storage and routes its mixed audio to Android while the browser is on screen. The standalone preview is silent.

## WebView preview build

Install Node 22+ with npm, JDK 21, SDK platforms 35 and 36, NDK 27.2.12479018, CMake 3.22.1 and the checkout's Rust toolchain. Set JAVA_HOME to a full JDK and ANDROID_HOME to the SDK. Run from Meta/Android/app.

```sh
rustup target add aarch64-linux-android
./gradlew assembleDebug assembleDebugAndroidTest lintDebug
```

Gradle runs npm ci with the web lockfile, then bundles the desktop dashboard renderer and Dark Reader with esbuild. It exports the desktop search catalog, site scripts and Comic Clank style. CMake calls ../build-blocker.sh for the ARM64 LibFetch static library. This uses the embedded domain resolver, with Rust's standard allocator. CMake also runs ../build-appearance.sh to compile the desktop Rust dashboard validator and page appearance policy with an Android URL adapter. Output is app/build/outputs/apk/debug/app-debug.apk.

## Emulator checks

Use a disposable ARM64 API 35+ emulator. Set ANDROID_SERIAL if more than one device is visible.

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb install -r app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb shell am instrument -w org.gribble.browser.test/org.gribble.browser.BrowserChecks
adb shell am instrument -w -e only download-queue org.gribble.browser.test/org.gribble.browser.BrowserChecks
```

The download-queue check exercises native scheduling, rename, retry and a local v2-only metadata preview without joining a swarm. Look for PASS browser checks. The fixture loads synthetic HTML into WebView. Checks cover stack membership, tab selection, storage, cookies, user agent restoration, search, native request filtering, desktop script injection, appearance engines, policy backup, schedules, exceptions, dashboard transfers, per-tab audio, lazy tabs and discarding. Keep the emulator unlocked for media focus.

The browser background runs in a separate offline WebView. Website appearance uses the native policy and local Dark Reader library on HTTPS pages with JavaScript enabled. The six compatibility files ship with the APK. Optional updates use a single upstream revision and native validation. No code is fetched during an update.

## Android filtering

The Android build exports the desktop Brave and uBO catalogs, public suffix data, procedural evaluator and reviewed resource packs. New starter profiles and profiles with the previous enabled EasyList and EasyPrivacy pair fetch recommended HTTPS lists. Custom selections and explicit removals are preserved. Automatic fetching requires content blocking, automatic connections and filter updates. While browsing, Gribble checks on resume and every 15 minutes for enabled lists older than 24 hours or missing files. Failed downloads keep the last copy and retry after an hour. Local imports stay local.

WebView exposes only some resource types. Its request callback misses WebSockets and inline scripts. Cosmetic rules and packaged scriptlets run in top-level HTTPS pages with JavaScript enabled. They can miss early inline code. Reload a page to reapply network filtering or clear existing scriptlet effects. Private requests stay out of the log and count.

## Renderer work

The integrated browser needs the native dependencies and CMake configuration. The [ARM64 checks](RendererChecks.md) exercise a sandboxed WebContent child and the Gribble IPC transport on an emulator. Use the integrated APK to test service startup, the desktop settings editor, Android input and live website rendering.

Run `./build-android.sh deps --dry-run` from Meta/Android to inspect the package plan. Use a vcpkg Git checkout containing the manifest baseline. The driver derives Android port overrides under Build/vcpkg-android and uses API 35. Run `./build-android.sh deps` once and inspect failures before running `./build-android.sh cmake`. Configuration uses Build/android-renderer. The separate `./build-android.sh apk` command builds the WebView preview.

## Google Play candidate

From Meta/Android/app, run `./gradlew -Pgribble.play=true :app:bundleRelease` for WebView with CC BY Twemoji. Add `-Pgribble.kitchen=/absolute/path/to/kitchen.pack` for the full offline artwork candidate. Verify redistribution rights for the pack and embedded Kitchen sprites before distribution. Omit gribble.runtime in either case. Regular builds retain their artwork options.

Both commands write `app/build/outputs/bundle/release/app-release.aab`. Save each output separately. The full pack must be stored uncompressed in the generated base APK for AssetManager.openFd.

Before submission, verify the version code against Play Console. Sign a copy with the authorized upload key using jarsigner, then use bundletool validate and build-apks. Check generated splits for signing, 16 KiB alignment and installation on ARM64 Android 15 and 16+. Confirm the published privacy policy matches app/src/main/assets/privacy.txt. Never put signing material in the checkout.
