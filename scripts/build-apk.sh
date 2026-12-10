#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the Android app (app/) into build/apk/prismguest.apk with the SDK's command line
# tools (no Gradle). The app carries ikernel (build/android/ikernel, scripts/build.sh) as
# a native library: the one place in a package an app may execute a file from.
# Debuggable, so that run-as can put the firmware into its data directory.
set -e
cd "$(dirname "$0")/.."
SDK="${ANDROID_HOME:-$HOME/dev/env/android-sdk}"
BT="$SDK/build-tools/$(ls "$SDK/build-tools" | sort -V | tail -1)"
JAR="$SDK/platforms/android-36/android.jar"
O=build/apk
rm -rf "$O" && mkdir -p "$O/classes" "$O/dex" "$O/gen"
"$BT/aapt2" compile --dir app/res -o "$O/res.zip"
"$BT/aapt2" link --debug-mode -o "$O/base.apk" -I "$JAR" --manifest app/AndroidManifest.xml --java "$O/gen" \
  "$O/res.zip"
javac --release 8 -Xlint:-options -cp "$JAR" -d "$O/classes" $(find app/src "$O/gen" -name '*.java')
"$BT/d8" --lib "$JAR" --min-api 26 --output "$O/dex" $(find "$O/classes" -name '*.class')
(cd "$O/dex" && zip -q -j ../base.apk classes.dex)
mkdir -p "$O/lib/arm64-v8a"
cp build/android/ikernel "$O/lib/arm64-v8a/libikernel.so"
# The display link's two native pieces: the app's library and the relay a host of another user
# runs as the app's (tools/display-relay.c), a program named as a library so that it is unpacked.
NDK="${ANDROID_NDK:-$SDK/ndk/29.0.14206865}"
CC="$NDK/toolchains/llvm/prebuilt/$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)/bin/aarch64-linux-android29-clang"
"$CC" -O2 -Wall -Wextra -shared -fPIC -o "$O/lib/arm64-v8a/libidroidpanel.so" app/jni/display.c third_party/lz4/lz4.c \
  -landroid -lnativewindow -ljnigraphics -llog -ldl
"$CC" -O2 -Wall -Wextra -fPIE -pie -o "$O/lib/arm64-v8a/libidroidrelay.so" tools/display-relay.c
(cd "$O" && zip -q base.apk lib/arm64-v8a/libikernel.so lib/arm64-v8a/libidroidpanel.so lib/arm64-v8a/libidroidrelay.so)
# Hardware rendering, where it is built (scripts/build-gpu.sh; gpu/README.md): the GPU's
# host, its library and the library's compile helper, programs named as libraries like
# ikernel, without their debug information; and iOS's side, the Metal bundle, as assets
# the app puts into the root (app/src/.../Gpu.java).
if [ -f build/gpu/host/bin/gpu-host ] && [ -d build/gpu/bundle/reims-graphics.bundle ]; then
  STRIP="$(dirname "$CC")/llvm-strip"
  "$STRIP" -o "$O/lib/arm64-v8a/libgpuhost.so" build/gpu/host/bin/gpu-host
  # build-gpu lib produces the runtime and its matching compiler in dist.
  # A standalone prebuilt host has only the copies shipped alongside it.
  gpu_runtime=build/gpu/host
  if [ -d build/gpu/dist ]; then gpu_runtime=build/gpu/dist; fi
  "$STRIP" -o "$O/lib/arm64-v8a/libreims_vgpu.so" "$gpu_runtime/lib/libreims_vgpu.so"
  "$STRIP" -o "$O/lib/arm64-v8a/libreims_vgpu_compile.so" "$gpu_runtime/bin/reims-vgpu-compile"
  mkdir -p "$O/assets/gpu"
  python3 scripts/prepare-panvk.py "$O/lib/arm64-v8a"
  cp -R gpu/panvk/licenses "$O/assets/gpu/panvk-licenses"
  SHADERS="$NDK/shader-tools/$(ls "$NDK/shader-tools" | head -1)"
  for stage in vert frag; do
    "$SHADERS/glslc" -mfmt=c "gpu/panvk/probe/tri.$stage" -o "$O/tri.$stage.inc"
  done
  "$CC" -std=c11 -O2 -Wall -Wextra -Werror -I "$O" gpu/panvk/probe/triangle.c -ldl -o "$O/lib/arm64-v8a/libprismraster.so"
  cp -R build/gpu/bundle/reims-graphics.bundle "$O/assets/gpu/"
  (cd "$O" && zip -q -r base.apk lib/arm64-v8a/libgpuhost.so lib/arm64-v8a/libreims_vgpu.so \
    lib/arm64-v8a/libreims_vgpu_compile.so lib/arm64-v8a/libvulkan_panfrost.so lib/arm64-v8a/libprismraster.so assets/gpu)
else
  echo "build-apk.sh: no build/gpu: the app will draw on the CPU"
fi
# The firmware's preparation on the device (tools/fwprep, Go with cgo for LZFSE): what the
# app's first-run guide runs after the download (app/src/.../FirmwareInstall.java).
if command -v go >/dev/null; then
  scripts/build-fwprep.sh android
  cp build/android/fwprep "$O/lib/arm64-v8a/libfwprep.so"
  (cd "$O" && zip -q base.apk lib/arm64-v8a/libfwprep.so)
  # The licenses of what it links, Go's and the modules' (the module cache writes a capital
  # as "!" and the small letter), for the settings' license page (SettingsActivity).
  MODS="$(go env GOMODCACHE)"
  mkdir -p "$O/assets"
  {
    echo "== Go $(go env GOVERSION)"; cat "$(go env GOROOT)/LICENSE"; echo
    go version -m build/android/fwprep | awk '$1 == "dep" { print $2, $3 }' | while read -r mod ver; do
      dir="$MODS/$(echo "$mod" | sed 's/[A-Z]/!&/g' | tr 'A-Z' 'a-z')@$ver"
      lic="$(ls "$dir"/LICENSE* "$dir"/LICENCE* "$dir"/COPYING* "$dir"/UNLICENSE* 2>/dev/null | head -1)"
      echo "== $mod $ver"
      if [ -n "$lic" ]; then cat "$lic"; else echo "(no license file: https://pkg.go.dev/$mod@$ver)"; fi
      echo
    done
  } > "$O/assets/NOTICES.txt"
  (cd "$O" && zip -q base.apk assets/NOTICES.txt)
else
  echo "build-apk.sh: no Go: the app cannot prepare a downloaded firmware"
fi
# The speaker's driver (scripts/build-audio.sh), which the app puts into the root at every boot
# (app/src/.../GuestFiles.java).
if [ -f build/guest-audio/iDroidAudio.driver/iDroidAudio ]; then
  mkdir -p "$O/assets/audio"
  cp -R build/guest-audio/iDroidAudio.driver "$O/assets/audio/"
  (cd "$O" && zip -q -r base.apk assets/audio)
else
  echo "build-apk.sh: no build/guest-audio: iOS will have no sound device"
fi
# The app installer's daemon (scripts/build-installer.sh), put into the root at every boot
# with its launchd job (GuestFiles; the job needs libfwprep.so, below).
if [ -f build/guest-installer/idroid-installd ]; then
  mkdir -p "$O/assets/installer"
  cp build/guest-installer/idroid-installd "$O/assets/installer/"
  (cd "$O" && zip -q -r base.apk assets/installer)
else
  echo "build-apk.sh: no build/guest-installer: IPA files cannot be installed"
fi
# The app's own license, for the settings' license page.
mkdir -p "$O/assets" && cp LICENSE "$O/assets/LICENSE"
(cd "$O" && zip -q base.apk assets/LICENSE)
"$BT/zipalign" -f 4 "$O/base.apk" "$O/aligned.apk"
# Release signing is explicit. Keeping the aligned APK also permits signing offline.
if [ "${PRISMGUEST_UNSIGNED:-0}" = 1 ]; then
  cp "$O/aligned.apk" "$O/prismguest-unsigned.apk"
  exit 0
fi
KS="${PRISMGUEST_KEYSTORE:-build/debug.keystore}"
if [ ! -f "$KS" ]; then
  if [ "${PRISMGUEST_DEV_KEY:-0}" != 1 ]; then
    echo "Provide PRISMGUEST_KEYSTORE, set PRISMGUEST_UNSIGNED=1, or explicitly request a local development key with PRISMGUEST_DEV_KEY=1." >&2
    exit 1
  fi
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias debug -keyalg RSA \
    -keysize 2048 -validity 10000 -dname "CN=PrismGuest development" >/dev/null 2>&1
fi
set -- --ks "$KS" --ks-pass "${PRISMGUEST_STORE_PASS:-pass:android}"
if [ -n "${PRISMGUEST_KEY_PASS:-}" ]; then
  set -- "$@" --key-pass "$PRISMGUEST_KEY_PASS"
fi
"$BT/apksigner" sign "$@" --out "$O/prismguest.apk" "$O/aligned.apk"
"$BT/apksigner" verify "$O/prismguest.apk"
