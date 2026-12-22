#!/bin/bash
set -eu
cd "$(dirname "$0")"
runtime=${1:?Pass the absolute directory printed by stage-runtime.py}
output=${2:?Pass an absolute APK destination}
sdk=${ANDROID_SDK_ROOT:?}
bt="$sdk/build-tools/35.0.0"
android="$sdk/platforms/android-35/android.jar"
build=$(mktemp -d)
mkdir "$build/classes"
javac --release 11 -classpath "$android" -d "$build/classes" RenderActivity.java LiveSurface.java ViewportDialogs.java KitchenPack.java
"$bt/d8" --min-api 34 --lib "$android" --output "$build" "$build"/classes/org/gribble/renderercheck/*.class
"$bt/aapt2" link -I "$android" --manifest AndroidManifest.xml -o "$build/test.apk"
python3 bundle.py "$runtime" "$build/runtime"
python3 - "$build" <<'PY'
import sys
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

build = Path(sys.argv[1])
with ZipFile(build / "test.apk", "a", ZIP_DEFLATED, compresslevel=1) as apk:
    apk.write(build / "classes.dex", "classes.dex")
    for folder, prefix in (("assets", "assets"), ("jniLibs", "lib")):
        root = build / "runtime" / folder
        for file in sorted(root.rglob("*")):
            if file.is_file():
                apk.write(file, f"{prefix}/{file.relative_to(root)}", compress_type=0 if file.name == "share.zip" else ZIP_DEFLATED)
PY
"$bt/zipalign" -f 4 "$build/test.apk" "$build/aligned.apk"
"$bt/apksigner" sign --ks "$HOME/.android/debug.keystore" --ks-key-alias androiddebugkey --ks-pass pass:android --out "$output" "$build/aligned.apk"
"$bt/apksigner" verify "$output"
echo "$output"
