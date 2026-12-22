#!/bin/sh
# Run after installing the integrated debug and AndroidTest APKs on a test AVD.
set -eu
: "${ANDROID_SERIAL:?Select a disposable Android emulator}"
case "$ANDROID_SERIAL" in emulator-*) ;; *) exit 1 ;; esac
dir=$(mktemp -d)
trap 'rm -f "$dir/local.p12"; rmdir "$dir"; adb shell run-as org.gribble.browser rm -f cache/playback.p12' EXIT
keytool -genkeypair -storetype PKCS12 -keystore "$dir/local.p12" -storepass loopback -alias local -keyalg RSA -validity 1 -dname CN=localhost -ext SAN=IP:127.0.0.1,DNS:udp.gribble.test,DNS:tls.gribble.test -ext BC=ca:true
adb shell -T 'run-as org.gribble.browser sh -c "cat > cache/playback.p12"' < "$dir/local.p12"
result=$(adb shell am instrument -w -e only native-playback org.gribble.browser.test/org.gribble.browser.BrowserChecks)
printf '%s\n' "$result"
echo "$result" | grep -q 'PASS browser checks'
