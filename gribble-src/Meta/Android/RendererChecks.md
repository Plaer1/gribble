# ARM64 WebContent checks

Use an Android 15 ARM64 test emulator with ANDROID_SERIAL set to its adb serial. From Meta/Android after the dependency build, run the following in a shell with the NDK and SDK configured.

```sh
set -eu
./build-android.sh cmake
cmake --build ../../Build/android-renderer --target WebContent AndroidIPCCheck --parallel 2
runtime=$(python3 stage-runtime.py ladybird-ipc-check ladybird-render)
dir=/data/local/tmp/$(basename "$runtime")
adb -s "$ANDROID_SERIAL" shell "mkdir '$dir'"
adb -s "$ANDROID_SERIAL" push "$runtime/." "$dir/"
adb -s "$ANDROID_SERIAL" shell "cd '$dir' && export LD_LIBRARY_PATH='$dir/lib' &&
  ./bin/loader-check \$(cat libraries.txt) &&
  ./bin/ladybird-render --help &&
  timeout 35 ./bin/ladybird-ipc-check &&
  timeout 35 ./bin/ladybird-ipc-check --renderer"
adb -s "$ANDROID_SERIAL" logcat -d -t 100 -s Serenity:I
```

Check for exit 0 and both success messages. The first test exchanges 256 KiB each way. The second uses the generated RequestStorageWriteDrain and checks the matching DidDrainStorageWrites nonce before closing the transport. WebContent receives its ipc descriptor from the parent. Running it directly with --headless omits that descriptor.

The shell tests run outside the APK. They exercise startup and dispatch without creating a page. A real app still needs an Android process host, supporting services, input handling and a surface for frames.

## Offline page

Use the Android dependency manifest with FreeType enabled for Skia. Run the following from Meta/Android after configuring the build. Use a fresh stage so a stale image cannot pass the screenshot check.

```sh
set -eu
cmake --build ../../Build/android-renderer --parallel 3 --target Hub WebContent RequestServer ImageDecoder Compositor SystemProbe MediaServer AudioServer VideoDecoderServer
runtime=$(python3 stage-runtime.py ladybird-hub ladybird-render ladybird-net ladybird-image ladybird-gpu ladybird-probe ladybird-media ladybird-audio ladybird-video)
python3 deploy-runtime.py "$runtime"
python3 check-page.py "$runtime" "$runtime.png"
```

This check launches the desktop headless Hub twice with isolated profiles. It requires JavaScript-generated text followed by a 360 × 240 PNG. Inspect the PNG for the same text and border. No external site or APK profile is required.


## Network and trust checks

Use Python 3.11+, JDK 21, OpenSSL 3+, SDK platform 35 and build-tools 35.0.0. Set ANDROID_SDK_ROOT and put adb and javac on PATH. After the previous stage, run the following.

```sh
python3 deploy-runtime.py --verify-only "$runtime"
python3 check-network.py "$runtime"
```

The network check loads a localhost fixture over adb reverse, including separate CSS and JavaScript. It reads accepted issuers from the emulator using AndroidTestRoots.java. A temporary self-signed certificate must fail with those roots, succeed with explicit test trust, and fail again for a mismatched hostname. The private key stays on the host. Hub can also attempt background list refreshes. The test uses isolated profiles and does not verify those updates.

## App process check

The diagnostic package org.gribble.renderercheck is separate from org.gribble.browser. It requires API 35 ARM64, the debug keystore at ~/.android/debug.keystore and the full six-service runtime above. Use an absolute new APK output path.

```sh
bash renderer-test/build.sh "$runtime" "$runtime.apk"
adb -s "$ANDROID_SERIAL" install --no-incremental -r "$runtime.apk"
adb -s "$ANDROID_SERIAL" shell am start -W -n org.gribble.renderercheck/.RenderActivity
```

The default activity opens the bundled Gribble about:settings#appearance on a SurfaceView. This profile is independent of the Android browser. Switch theme, enable a pattern, select a different pattern, adjust its color and drag a slider. Open the Dark Reader controls, change engine and cancel another selection. Relaunch with the following command and verify the saved controls. Check cache/hub.log and the crash directory after each cold start.

```sh
adb -s "$ANDROID_SERIAL" shell am start -S -W -n org.gribble.renderercheck/.RenderActivity
adb -s "$ANDROID_SERIAL" shell run-as org.gribble.renderercheck cat files/XDG_CONFIG_HOME/Ladybird/Settings.json
adb -s "$ANDROID_SERIAL" shell run-as org.gribble.renderercheck ls files/XDG_DATA_HOME/Ladybird/CrashReports
```

To test the local renderer-test/viewport.html fixture, start a fresh activity.

```sh
adb -s "$ANDROID_SERIAL" shell am start -S -W -n org.gribble.renderercheck/.RenderActivity --ez fixture true
```

Check that the progress bar moves and two taps increment the counter. Enter text and delete one character. Hide the keyboard, follow the end link and press Back. The count and text should survive history traversal, rotation and leaving and reopening the activity. Press Back at the beginning of history to exit and check the helpers have stopped.

To compare the original static fixture with the shell result, start a new instance in snapshot mode and wait for the mint text.

```sh
adb -s "$ANDROID_SERIAL" shell am start -S -W -n org.gribble.renderercheck/.RenderActivity --ez snapshot true
```

```sh
adb -s "$ANDROID_SERIAL" exec-out run-as org.gribble.renderercheck cat cache/frame.png > "$runtime-app.png"
cmp "$runtime.png" "$runtime-app.png"
```

The diagnostic uses CPU painting. The interactive mode maps one application-private RGBA frame, and Hub waits for acknowledgement before writing another. It takes no URL from intents. Inspect the GribbleCheck and Serenity log tags or use run-as to read cache/hub.log if it fails. Network trust snapshots in the separate shell check do not configure this APK.

## Integrated browser settings

Use a staged runtime from the same source revision as the app. From the Android Gradle root, with the SDK and JDK configured, run

```sh
./gradlew -Pgribble.runtime="$runtime" assembleDebug assembleDebugAndroidTest
adb -s "$ANDROID_SERIAL" install --no-incremental -r app/build/outputs/apk/debug/app-debug.apk
adb -s "$ANDROID_SERIAL" install --no-incremental -r app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb -s "$ANDROID_SERIAL" shell am instrument -w -e only desktop-editor org.gribble.browser.test/org.gribble.browser.BrowserChecks
```

Run instrumentation on a disposable Android 15 ARM64 emulator. Pass -e only selection to check the floating search toolbar with an offline page. Omit the only argument for the full browser checks. A build without gribble.runtime keeps the Android panels and excludes the native runtime.

Open Settings → Desktop settings from the dashboard. Appearance and Tabs and startup open in the Gribble renderer. Apply transfers current theme, supported interface options, background patterns, Dark Reader options, search providers and shortcuts, shared tab behavior, startup URLs, lazy restore, new tab mode, memory intervals, camera, microphone, approximate location, autoplay, their site exceptions, Global Privacy Control, automatic connections, preferred website languages, supported blocking preferences, feedback shortcut, local crash review choice and Debug menu. Check that Filter lists reflects installed Android lists. Manage downloads and the blocking log in the Android panel. Data removal opens a separate Android review after Apply. Cancel discards the draft. Check that inline address editing reaches the Android tab panel, a dashboard pattern survives browser restart and the helpers stop on exit. Android handles private overrides. Check separate phone and wide tab placement, overflow, sleeping dimming and unread markers from Tabs and startup. Mouse still uses the Android panel. Test Feedback and Advanced handoffs via Apply. Regular browsing uses Android System WebView.

Check Appearance → Website dark appearance. Request import, export or a compatibility update and tap Apply. Cancel at the Android picker or review. Repeat with the full-screen pattern preview. Check website scheme on an open page, then verify text size, tab search and new-tab bookmarks after reopening settings.

For the optional site-fixture instrumentation mode, use a disposable emulator with the integrated runtime. Open Desktop settings → Appearance → Website dark appearance. Check that only https://theme.invalid is shown. Stage a site rule, request stylesheet export and tap Apply. Save gribble-site.css and verify the letter-spacing rule. Exit Android Settings within four minutes to end the manual fixture. The fixture result only confirms setup and teardown. Inspect the UI and CSS separately.

In desktop Privacy, change cookie acceptance and the history default, then cancel and reopen. Check that Permissions keeps the chosen built-in styles while JavaScript is off. Change the language target without invoking translation. Check Apply routes for manual memory controls, the script editor, filter lists and request log. Only the latest selected destination should open.

## Native website preview

On an integrated build, open Settings → Advanced → Open Gribble native preview. Enter example.com, tap Go, follow the IANA link, check Back, Forward and Reload, then tap Done. Verify that cache/native-pages is empty and renderer helpers have exited. A forced app stop can leave a temporary profile until the next browser or preview launch.

For a visual check on a disposable emulator with internet access, run
`adb -s "$ANDROID_SERIAL" shell am instrument -w -e only native-art org.gribble.browser.test/org.gribble.browser.BrowserChecks`.
Tap Go and inspect Matrix rain on example.com, then tap Done within 120 seconds. Repeat with native-still for stationary rain and native-detect for the site's own dark colors. Inspect the frames manually.

Run the same fixture command with native-script-off and native-script-on in separate sessions. Tap Go on the prefilled JavaScript test page, compare dynamic content and check https://httpbin.org/headers for fr-CA,fr,ja,en-US. Tap Done within 120 seconds for each run. Both checks need internet access.

## Live page style

Use the browser menu to check Dark Reader, Patterns, Desktop settings and Native preview. Apply in the desktop editor should return to Android settings once. In the preview, load example.com and tap Style. Disable site theme detection, choose Matrix rain and Apply. Scroll, change the pattern to Petals and check the scroll position. Cancel a change, switch off Dark Reader for this site, then Reset. Verify the starting style is restored. Done should leave regular settings unchanged.

## Native element styling

On the disposable emulator, run the native-art test command above with native-elements. Tap Go and verify example.com paragraphs get a card background. The Invert rule for other.invalid should have no effect. Choose Style → Invert, tap a paragraph, repeat the selection, then apply a brightness adjustment. Verify the inversion persists. Try Stop and Android Back during a pick. Reset should restore only the original card styling. Use native-still to repeat with no original example.com rules. Finish each fixture using Done within 120 seconds. The test compares the saved rules before and after. Inspect the actual page and toolbar state separately.

## Installed compatibility rules

Use a disposable emulator without an existing Dark Reader download. Run BrowserChecks with -e only compatibility for cache validation and reset. For a manual check, run editor-data and look for Installed site fixes in Website dark appearance. Cancel, then use editor-bundled and check the source and data ID change. Compare native-data with native-still by tapping Go on example.com and finishing with Done within two minutes. Only native-data should give paragraphs a dashed green border. The fixture supplies the six files locally and checks the update opt-in after reset. It does not exercise downloading from GitHub.

## Dark Reader updates

On a disposable emulator without installed site fixes, run BrowserChecks with -e only update-checks. This covers opt-in and interval gating, duplicate starts, disabling automatic connections, failed and unchanged checks, restore and all five local rule examples. The separate -e only live-compatibility test contacts GitHub for one commit and the six pinned files, stages them for Hub and restores bundled data. Inspect GribbleCheck in logcat for the revision.

In the phone menu open Dark Reader, then Compatibility data from the section list. Check for updates and exit settings immediately. Reopen the panel and check the result and the last successful time. Repeat online, offline, then restore bundled data. Check on launch should stay off. Type a local rule, switch category and return. Cancel should discard only that draft.

## Live website preferences and playback

Run `./build-android.sh integrated` from Meta/Android after configuring the native build. Install both debug APKs on a disposable emulator. With ANDROID_SERIAL set and adb and keytool on PATH, run `./check-native-playback.sh`. This launches a private loopback HTTPS fixture using a short-lived key and a test-only Gribble profile. It checks the navigator language and privacy signals, muted WebM and quiet WAV playback, global rules and origin exceptions. It checks AudioTrack progress, mute, resume, background suppression and shutdown. Only the integrated tab and this test create the private audio pipe.

Run BrowserChecks with `-e only native-website-prefs` to verify request headers at httpbingo.org and the complete language catalog. The other native checks include `native-site-fixes`, `native-blocking`, `page-find` and `native-tab`.
