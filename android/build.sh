#!/bin/bash
# Builds dist/durango-port.apk without Gradle (same idea as aziib's build.sh). Linux, macOS or Git Bash.
# Needs: JDK 11+, CMake, Ninja, Android SDK with build-tools, platform and NDK.
set -e
cd "$(dirname "$0")/.."
: "${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK folder}"
BT_VERSION=${BT_VERSION:-36.0.0}; API=${API:-36}; NDK_VERSION=${NDK_VERSION:-28.2.13676358}
NDK=${ANDROID_NDK_ROOT:-$ANDROID_HOME/ndk/$NDK_VERSION}; BT=$ANDROID_HOME/build-tools/$BT_VERSION; J=$ANDROID_HOME/platforms/android-$API/android.jar
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) X=.exe; HOST=windows-x86_64;; Darwin) X=; HOST=darwin-x86_64;; *) X=; HOST=linux-x86_64;; esac
for f in "$BT/aapt2$X" "$J" "$NDK/build/cmake/android.toolchain.cmake"; do [ -f "$f" ] || { echo "Missing: $f"; exit 1; }; done

cmake -S android -B build/android -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29
cmake --build build/android

B=build/apk; rm -rf $B; mkdir -p $B/classes $B/dex $B/lib/arm64-v8a dist
"$BT/aapt2$X" link -o $B/base.apk -I "$J" --manifest android/AndroidManifest.xml
find android/java -name '*.java' > $B/sources.txt
javac -encoding UTF-8 -nowarn -source 11 -target 11 -classpath "$J" -d $B/classes @$B/sources.txt
(cd $B/classes && jar cf ../classes.jar .)
java -cp "$BT/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 29 --lib "$J" --output $B/dex $B/classes.jar
STRIP=$NDK/toolchains/llvm/prebuilt/$HOST/bin/llvm-strip$X
"$STRIP" -o $B/lib/arm64-v8a/libdurango_native.so build/android/libdurango_native.so
# the hooks of libadrenotools must sit in the library folder of the app (they are loaded from there)
LIBS="lib/arm64-v8a/libdurango_native.so"
for h in libhook_impl.so libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so; do
  f=$(find build/android -name "$h" | head -1)
  [ -n "$f" ] || { echo "Missing $h"; exit 1; }
  "$STRIP" -o $B/lib/arm64-v8a/$h "$f"; LIBS="$LIBS lib/arm64-v8a/$h"
done
cp $B/base.apk $B/u.apk
JARGS=""; for l in $LIBS; do JARGS="$JARGS -C . $l"; done
(cd $B && jar uf u.apk -C dex classes.dex $JARGS)
"$BT/zipalign$X" -f -p 4 $B/u.apk $B/a.apk
# A debug key is committed on purpose, so that every build (CI or local) installs over the previous one. Never use it for anything else.
K=android/debug.keystore
[ -f $K ] || keytool -genkeypair -keystore $K -storepass android -keypass android -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Debug"
java -jar "$BT/lib/apksigner.jar" sign --ks $K --ks-pass pass:android --out dist/durango-port.apk $B/a.apk
java -jar "$BT/lib/apksigner.jar" verify dist/durango-port.apk
ls -l dist/durango-port.apk
