#!/bin/sh
# Builds the Android APK. Needs JAVA_HOME (JDK 17+), ANDROID_HOME (platform 35, NDK 28.2), CMake, Ninja.
# ABI=arm64-v8a (default) or x86_64; JOBS limits parallel compilers.
set -eu
cd "$(dirname "$0")/.."
ABI=${ABI:-arm64-v8a}
NDK=$ANDROID_HOME/ndk/28.2.13676358
B=build/android-$ABI
cmake -S . -B "$B" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DCMAKE_CXX_MODULE_STD=OFF \
  -DANNO_BUILD_TESTS=OFF -DANNO_WARNINGS_AS_ERRORS=OFF -DANNO_SYSTEM_SDL=OFF
cmake --build "$B" --target open1503 -j "${JOBS:-3}"
OUT=android/app/src/main/jniLibs/$ABI
mkdir -p "$OUT"
case $ABI in arm64-v8a) T=aarch64-linux-android ;; *) T=x86_64-linux-android ;; esac
BIN=$(echo "$NDK"/toolchains/llvm/prebuilt/*)
"$BIN/bin/llvm-strip" -o "$OUT/libmain.so" "$(find "$B" -name libmain.so)"
"$BIN/bin/llvm-strip" -o "$OUT/libSDL3.so" "$(find "$B" -name libSDL3.so | head -1)"
cp "$BIN/sysroot/usr/lib/$T/libc++_shared.so" "$OUT/"
# The unstripped library turns the offsets in an error report into function names.
cp "$(find "$B" -name libmain.so)" "build/libmain-$ABI-$(sed -n 's/.*versionCode //p' android/app/build.gradle).so"
mkdir -p android/app/src/main/assets/data/ui
cp data/ui/*.txt android/app/src/main/assets/data/ui/
mkdir -p android/app/src/main/assets/data/effects
cp data/effects/building_fire.png data/effects/golondrina.bin android/app/src/main/assets/data/effects/
cd android && ./gradlew --no-daemon assembleDebug
echo "APK: android/app/build/outputs/apk/debug/app-debug.apk"
