# Gribble Android preview

The Compose browser hosts Android System WebView for HTTPS pages. Rust LibFetch handles the network checks in filter.cpp. The APK includes starter rules, desktop list catalogs, local filter imports, automatic subscription updates, dynamic rules, packaged redirect resources, CSS, procedural filters and reviewed scriptlets. Android navigation and storage remain separate from desktop LibWebView. The older GribbleNative and jni_bridge sources are dormant experiments. No renderer stub is linked.

## Integrated browser

For desktop settings and the experimental Gribble tab, configure the native build as described below. From Meta/Android run `./build-android.sh integrated`. Pass `--offline` to reuse cached Gradle dependencies. This builds the browser and its instrumentation APK together. Ordinary tabs still use System WebView. The Gribble tab has temporary storage and routes its mixed audio to Android while the browser is on screen. The standalone preview is silent.

## WebView preview build

Install Node 22+ with npm, JDK 21, SDK 35, NDK 27.2.12479018, CMake 3.22.1 and the checkout's Rust toolchain. Set JAVA_HOME to a full JDK and ANDROID_HOME to the SDK. Run from Meta/Android/app.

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
```

Look for PASS browser checks. The fixture loads synthetic HTML into WebView. Checks cover stack membership, tab selection, storage, cookies, user agent restoration, search, native request filtering, desktop script injection, appearance engines, policy backup, schedules, exceptions, dashboard transfers, per-tab audio, lazy tabs and discarding. Keep the emulator unlocked for media focus.

The browser background runs in a separate offline WebView. Website appearance uses the native policy and local Dark Reader library on HTTPS pages with JavaScript enabled. The six compatibility files ship with the APK. Optional updates use a single upstream revision and native validation. No code is fetched during an update.

## Android filtering

The Android build exports the desktop Brave and uBO catalogs, public suffix data, procedural evaluator and reviewed resource packs. New starter profiles and profiles with the previous enabled EasyList and EasyPrivacy pair fetch recommended HTTPS lists. Custom selections and explicit removals are preserved. Automatic fetching requires content blocking, automatic connections and filter updates. While browsing, Gribble checks on resume and every 15 minutes for enabled lists older than 24 hours or missing files. Failed downloads keep the last copy and retry after an hour. Local imports stay local.

WebView exposes only some resource types. Its request callback misses WebSockets and inline scripts. Cosmetic rules and packaged scriptlets run in top-level HTTPS pages with JavaScript enabled. They can miss early inline code. Reload a page to reapply network filtering or clear existing scriptlet effects. Private requests stay out of the log and count.

## Renderer work

The integrated browser needs the native dependencies and CMake configuration. The [ARM64 checks](RendererChecks.md) exercise a sandboxed WebContent child and the Gribble IPC transport on an emulator. Use the integrated APK to test service startup, the desktop settings editor, Android input and live website rendering.

Run `./build-android.sh deps --dry-run` from Meta/Android to inspect the package plan. Use a vcpkg Git checkout containing the manifest baseline. The driver derives Android port overrides under Build/vcpkg-android and uses API 35. Run `./build-android.sh deps` once and inspect failures before running `./build-android.sh cmake`. Configuration uses Build/android-renderer. The separate `./build-android.sh apk` command builds the WebView preview.
