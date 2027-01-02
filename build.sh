#!/usr/bin/env bash
# build.sh: the APK that prepares games on the device itself. The official APK (engine and menu, whose sources are
# only partly published) plus the tools its preparation script expects beside it, which it does not carry.
# The graphics engine is Ponpoko, built from engine/ (picanative's published source with our changes).
# ENGINE=official: the official APK's instead, to compare.
# Needs: Linux x86-64, git, curl, unzip, python3, cmake, ninja, a JDK 17+, cargo with the aarch64-linux-android target. Output: out/.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")" && pwd); W=$ROOT/work; DL=$W/dl; OUT=$ROOT/out
CTRN_TAG=v2026.12.18                                       # the official APK's release, and its tools/ and sysdata/
RECOMP=f12caa7361279225a78737e27f88e6dc3e505d1e            # zeranemesis/3dsrecomp, multi-jeux: ABI 6, as that engine's
ENGINE=${ENGINE:-ponpoko}; case $ENGINE in ponpoko|official) ;; *) echo "ENGINE is ponpoko or official, not $ENGINE" >&2; exit 1 ;; esac
mkdir -p "$DL" "$OUT"
get() { # name url sha256
  [ -f "$DL/$1" ] || { echo "== $1"; curl -fsSL --retry 8 -o "$DL/$1.part" "$2"; mv "$DL/$1.part" "$DL/$1"; }
  echo "$3  $DL/$1" | sha256sum -c --quiet
}
G=https://dl.google.com/android/repository C=https://repo1.maven.org/maven2/com/chaquo/python/target/3.14.8-0/target-3.14.8-0
get base.apk https://github.com/zeranemesis/ctrnative/releases/download/$CTRN_TAG/ctrnative-android-arm64.apk f97ab1fa1aa4a3dcc157a54c47a8d8939201f0c6cbccb3096c212a4e79355e07
get ndk.zip $G/android-ndk-r29-linux.zip 4abbbcdc842f3d4879206e9695d52709603e52dd68d3c1fff04b3b5e7a308ecf
get bt.zip $G/build-tools_r35_linux.zip bd3a4966912eb8b30ed0d00b0cda6b6543b949d5ffe00bea54c04c81e1561d88
get plat.zip $G/platform-35_r02.zip 0988cacad01b38a18a47bac14a0695f246bc76c1b06c0eeb8eb0dc825ab0c8e0
get zig.whl https://files.pythonhosted.org/packages/7e/ed/d6663a5e52c504944d578b9e0bfcb7857f292803bcd09ebe0d10fe2b293d/ziglang-0.16.0-py3-none-manylinux_2_17_aarch64.manylinux2014_aarch64.musllinux_1_1_aarch64.whl e27d409812b11e0fb89ed0200cf2e55b6464d43f9461553104e4a4f9a94a1fd5
get py-arm.zip $C-arm64-v8a.zip 13e1b17b2bd52983e13bf830a47317109f51a00ed23ecd91e8bc7d007c3f9033
get py-std.zip $C-stdlib.zip ee75692740405f62f4d0ca54e3838d17cf663b76d7f617edaf392d7f0afe1faf
get NotoSansJP-Regular.otf https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004/Sans/SubsetOTF/JP/NotoSansJP-Regular.otf dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073
get OFL.txt https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004/LICENSE 6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2
get sdl.tgz https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.10.tar.gz 0dc11d980ba17250200718fa4e28011da293f27ed92f92203afffe396811f307
# Dawn (WebGPU over Vulkan), a static library for Android: the build picanative names
[ $ENGINE = official ] || get dawn.tgz https://github.com/encounter/dawn-build/releases/download/v20260603.191052/dawn-android-aarch64.tar.gz 27d910dee1201fd1e5b6ac567f0ba2306ebf2135e9f40b6929976c365d38b09b
unpack() { # archive folder [members]: unpacked once; a stopped run starts it over
  local archive=$1 to=$W/$2; shift 2
  [ -f "$to/.whole" ] || { mkdir -p "$to"; unzip -qo "$DL/$archive" "$@" -d "$to"; touch "$to/.whole"; }
}
unpack ndk.zip ndk; unpack bt.zip bt; unpack plat.zip plat; unpack py-arm.zip py-arm; unpack base.apk base
unpack zig.whl zig ziglang/zig
NV=$W/ndk/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64; CC=$NV/bin/aarch64-linux-android29-clang
BT=$W/bt/android-15; JAR=$W/plat/android-35/android.jar; PY=$W/py-arm
[ -d "$W/ctrnative" ] || git clone -q --depth 1 -b $CTRN_TAG https://github.com/zeranemesis/ctrnative "$W/ctrnative"
[ -d "$W/3dsrecomp" ] || git clone -q https://github.com/zeranemesis/3dsrecomp "$W/3dsrecomp"
git -C "$W/3dsrecomp" checkout -q --force --detach $RECOMP
git -C "$W/3dsrecomp" apply "$ROOT"/patches/3dsrecomp-*.patch "$ROOT"/patches/recompiler-pieces.patch # (the last changes nothing in a whole game's code)

[ -d "$W/SDL-release-3.4.10" ] || tar xzf "$DL/sdl.tgz" -C "$W" SDL-release-3.4.10/include
STAGE=$(mktemp -d "$W/stage.XXXXXX"); trap 'rm -rf "${STAGE:?}"' EXIT # what this run assembles
echo "== native tools"
L=$STAGE/lib/arm64-v8a; mkdir -p "$L"; cp "$W"/base/lib/arm64-v8a/*.so "$L"
# the host (libmain.so: the 3DS's kernel and services, the frame rate) built from its published source with our changes,
# against the engine chosen. For any 64-bit ARM, tuned for small cores: phones without ARMv8.2 are still kept out by the
# official APK's engine alone
H=$STAGE/host; mkdir -p "$H/src" "$H/engine/SDL3"
git -C "$W/ctrnative" archive HEAD | tar x -C "$H/src"
for p in class-loader frame-rate device-script touch-controls fast-cores guard-maperr close-application wait-shaders game-menu new-3ds log-file hardware-float prepare-again keep-learned image-cap new-code interrupt-queue watch-memory transfer-ahead stand-by new-pictures stall-report screen-ready native-marks; do patch -s -d "$H/src" -p1 < "$ROOT/patches/ctrnative-$p.patch"; done
if [ $ENGINE = ponpoko ]; then
  # for any 64-bit ARM (the NDK's own calls take the newer atomics where the processor has them), and linked to the
  # official APK's SDL, which stays: its Java side is in that APK's classes
  E=$STAGE/engine; mkdir -p "$E/dawn"; tar xzf "$DL/dawn.tgz" -C "$E/dawn"
  cmake -G Ninja -S "$ROOT/engine" -B "$E/build" -DCMAKE_BUILD_TYPE=Release -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
    -DCMAKE_TOOLCHAIN_FILE="$W/ndk/android-ndk-r29/build/cmake/android.toolchain.cmake" \
    -DPICANATIVE_DAWN_ANDROID="$E/dawn" -DPICANATIVE_SDL3_LIBRARY="$L/libSDL3.so" \
    -DPICANATIVE_SDL3_INCLUDE="$W/SDL-release-3.4.10/include" "-DCMAKE_CXX_FLAGS=-O2 -mtune=cortex-a55" > /dev/null
  ninja -C "$E/build" --quiet picanative_api
  "$NV/bin/llvm-strip" --strip-unneeded "$E/build/libpicanative_engine.so" -o "$L/libpicanative_engine.so"
fi
cp "$L/libpicanative_engine.so" "$H/engine/"; cp "$L/libSDL3.so" "$H/engine/SDL3/"
cmake -G Ninja -S "$H/src" -B "$H/build" -DCMAKE_BUILD_TYPE=Release -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DCMAKE_TOOLCHAIN_FILE="$W/ndk/android-ndk-r29/build/cmake/android.toolchain.cmake" -DRECOMP_DIR="$W/3dsrecomp/abi" \
  -DPICANATIVE_DIR="$ROOT/engine" -DPICANATIVE_ANDROID_BUILD="$H/engine" -DSDL3_INCLUDE="$W/SDL-release-3.4.10/include" \
  -DCTRN_VERSION=$CTRN_TAG "-DCMAKE_CXX_FLAGS=-O3 -march=armv8-a -mtune=cortex-a55" > /dev/null
ninja -C "$H/build" --quiet
"$NV/bin/llvm-strip" --strip-unneeded "$H/build/libmain.so" -o "$L/libmain.so"
# the name Java looks for: another one is an error only once a button is touched
"$NV/bin/llvm-nm" -D "$L/libmain.so" | grep ' T Java_trinuki_menu_TouchControls_hold$' > /dev/null || { echo "libmain.so: no TouchControls.hold"; exit 1; }
(cd "$W/3dsrecomp" && CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=$CC cargo build -q --release --target aarch64-linux-android)
cp "$W/3dsrecomp/target/aarch64-linux-android/release/3dsrecomp" "$L/lib3dsrecomp.so"
# the Nintendo DS side (nds/): its converter, and the engine that runs what it makes
cmake -G Ninja -S "$ROOT/nds" -B "$STAGE/nds" -DCMAKE_BUILD_TYPE=Release -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DCMAKE_TOOLCHAIN_FILE="$W/ndk/android-ndk-r29/build/cmake/android.toolchain.cmake" "-DCMAKE_CXX_FLAGS=-O2 -mtune=cortex-a55" > /dev/null
ninja -C "$STAGE/nds" --quiet dsrecomp trinuki_ds
"$NV/bin/llvm-strip" "$STAGE/nds/dsrecomp" -o "$L/libdsrecomp.so"
"$NV/bin/llvm-strip" --strip-unneeded "$STAGE/nds/libtrinuki_ds.so" -o "$L/libtrinuki_ds.so"
$CC -O2 -Wall -DTOOL='"clang"' "$ROOT/native/launcher.c" -o "$L/libclang.so"
$CC -O2 -Wall -DTOOL='"ld.lld"' "$ROOT/native/launcher.c" -o "$L/liblld.so"
$CC -O2 -I"$PY/include/python3.14" "$ROOT/native/python.c" -L"$PY/jniLibs/arm64-v8a" -lpython3.14 -o "$L/libpython.so"
# SDL3 named by the program itself: the engine has no path of its own to it
$CC++ -std=c++20 -O2 -static-libstdc++ "$ROOT/native/pn_shaders.cpp" -L"$L" -Wl,--no-as-needed -lSDL3 -lpicanative_engine \
  -Wl,-rpath,'$ORIGIN' -Wl,--enable-new-dtags -Wl,--allow-shlib-undefined -o "$L/libpn_shaders.so"
"$NV/bin/llvm-strip" "$L"/lib{3dsrecomp,clang,lld,python,pn_shaders}.so
cp "$W/zig/ziglang/zig" "$L/libzig.so"

echo "== libpreparation.so (unpacked by the app at the first preparation)"
P=$STAGE/prep; mkdir -p "$P/py/lib/python3.14/lib-dynload" "$P/tx/usr/lib/clang/21/lib/linux" "$P/tx/usr/include"
unzip -qo "$DL/py-std.zip" -d "$P/py/lib/python3.14"
for m in "$PY"/lib-dynload/arm64-v8a/*.so; do
  case ${m##*/} in _xxtestfuzz*|xxlimited*|xxsubtype*|_ssl*|_sqlite3*) ;; *) cp "$m" "$P/py/lib/python3.14/lib-dynload/" ;; esac
done
cp "$PY"/jniLibs/arm64-v8a/{libpython3.14,libcrypto_python}.so "$P/py/lib/"
cp -r "$NV/lib/clang/21/include" "$P/tx/usr/lib/clang/21/"
cp "$NV/lib/clang/21/lib/linux/libclang_rt.builtins-aarch64-android.a" "$P/tx/usr/lib/clang/21/lib/linux/"
cp "$NV"/sysroot/usr/lib/aarch64-linux-android/29/crt{begin,end}_so.o "$P/tx/usr/lib/"
for h in "$NV"/sysroot/usr/include/*; do # the C headers alone
  case ${h##*/} in c++|i686*|arm-linux*|riscv*|x86_64*|vulkan|GLES*|EGL|SLES|OMXAL|media|camera|aaudio) ;; *) cp -r "$h" "$P/tx/usr/include/" ;; esac
done
git -C "$W/ctrnative" archive HEAD tools ':!tools/release' | tar x -C "$P"
patch -s -d "$P" -p1 < "$ROOT/patches/ctrnative-build-module.patch" # fewer compilers at once on a small memory
patch -s -d "$P" -p1 < "$ROOT/patches/ctrnative-siblings.patch" # a region's code moved as a whole: what is known of the other
patch -s -d "$P" -p1 < "$ROOT/patches/ctrnative-known-states.patch" # the draw states known of a game, for its other regions
patch -s -d "$P" -p1 < "$ROOT/patches/ctrnative-material-states.patch" # and those read in its files, or that most games use
cp "$ROOT/native/material_states.py" "$P/tools/"
mkdir "$P/ds"; cp "$ROOT/nds/include/abi.h" "$ROOT"/nds/third_party/arm-recomp-core/common/*.h "$P/ds/" # what a DS game's code includes
# the shaders translated ahead only save a wait: the engine translates what is missing as the game runs
sed -i 's/\(subprocess.run(\[str(translator), str(translated), str(shaders)\], \)check=True)/\1check=False)/' "$P/tools/ctrn.py"
grep -q 'str(shaders)\], check=False)' "$P/tools/ctrn.py"
# the shared font drawn here, copied there
[ -d "$W/pillow" ] || python3 -m pip install -q --target "$W/pillow" pillow==12.0.0
PYTHONPATH=$W/pillow python3 "$ROOT/native/font.py" "$P/tools/shared_font.py" "$DL/NotoSansJP-Regular.otf" "$P/tools/shared_font.bin"
cp "$DL/OFL.txt" "$P/tools/shared_font.LICENSE"
cat > "$P/tools/shared_font.py" <<'PY'
"""shared_font.py <out.bin>: the one drawn when the APK was built (native/font.py)"""
import shutil, sys
from pathlib import Path
shutil.copyfile(Path(__file__).with_suffix(".bin"), sys.argv[1])
PY
tar --sort=name --owner=0 --group=0 --mtime=@0 -cf - -C "$P" . | gzip -9n > "$L/libpreparation.so"

echo "== APK"
A=$STAGE; mkdir -p "$A/classes" "$A/dex" "$A/assets/sysdata"
BUILD=${BUILD:-6}; VERSION=${VERSION:-v0.1.$BUILD} # the workflow gives a higher BUILD each time:
CODE=${VERSION_CODE:-$(( $(tr -dc 0-9 <<< "$CTRN_TAG") * 100 + BUILD ))} # Android only installs a higher code over an app
# cloud save: this app's key at Dropbox, which is public (there is no secret). DROPBOX_KEY= builds without it
DROPBOX_KEY=${DROPBOX_KEY-354bh10xox4m0jr}
[[ $DROPBOX_KEY =~ ^[a-z0-9]*$ ]] || { echo "DROPBOX_KEY is letters and digits" >&2; exit 1; }
echo "$DROPBOX_KEY" > "$A/assets/dropbox.txt"
sed "s/VERSION_CODE/$CODE/;s/VERSION_NAME/$VERSION/;s/DROPBOX_KEY/${DROPBOX_KEY:-none}/" "$ROOT/AndroidManifest.xml" > "$A/AndroidManifest.xml"
cp "$W"/ctrnative/sysdata/*.romfs "$A/assets/sysdata/"
mkdir "$A/assets/licenses"; cp "$ROOT/LICENSE" "$A/assets/licenses/trinuki.txt"
# what the APK carries, each under its own license: Help's "Licenses and credits" shows them (Credits.java)
LI=$A/assets/licenses
cp "$W/ctrnative/LICENSE" "$LI/ctrnative.txt"; cp "$W/ctrnative/LICENSE" "$LI/3dsrecomp.txt" # (3dsrecomp: MIT, the same author; no file of its own)
tar xzf "$DL/sdl.tgz" -O SDL-release-3.4.10/LICENSE.txt > "$LI/sdl.txt"
unzip -p "$DL/zig.whl" ziglang/LICENSE > "$LI/zig.txt"; unzip -p "$DL/zig.whl" ziglang/lib/libcxx/LICENSE.TXT > "$LI/llvm.txt"
cp "$DL/OFL.txt" "$LI/noto.txt"; cp "$ROOT"/native/licenses/{python,chaquopy}.txt "$LI/"
for f in "$LI"/*.txt; do [ -s "$f" ] || { echo "empty license text: $f" >&2; exit 1; }; done
if [ $ENGINE = ponpoko ]; then # Help names the engine by its license
  cp "$ROOT/engine/LICENSE" "$A/assets/licenses/ponpoko.txt"; cp "$ROOT/engine/LICENSE-dawn" "$A/assets/licenses/dawn.txt"
fi
python3 "$ROOT/native/script.py" "$H/src/src/menu/menu.cpp" "$A/assets/prepare.sh" # the menu runs it
cat "$ROOT"/patches/3dsrecomp-*.patch "$ROOT/patches/ctrnative-build-module.patch" "$P/tools/engine_overrides"/*.c | sha256sum | cut -c1-16 > "$A/assets/recompiler.txt" # what a game's code is made with
cp "$ROOT/native/prepare-ds.sh" "$A/assets/"
cat "$ROOT"/nds/include/abi.h "$ROOT"/nds/src/{convert.cpp,convert.hpp,code.cpp} "$ROOT/native/prepare-ds.sh" | sha256sum | cut -c1-16 > "$A/assets/recompiler-ds.txt"
for d in "$ROOT"/nds/third_party/*/; do cat "$d"LICENSE* > "$A/assets/licenses/$(basename "$d").txt"; done
# our Java; the official APK's activity is only seen by the compiler (stubs/), its code comes in classes.dex
mkdir -p "$A/stubs"
javac -nowarn --release 11 -cp "$JAR" -d "$A/stubs" "$ROOT"/stubs/fr/portnatif/sm3dl/*.java
javac -nowarn -encoding UTF-8 --release 11 -cp "$JAR:$A/stubs" -d "$A/classes" "$ROOT"/java/fr/portnatif/ctrnative/*.java "$ROOT"/java/trinuki/menu/*.java
find "$A/classes" -name '*.class' -print0 | xargs -0 "$BT/d8" --release --min-api 29 --lib "$JAR" --classpath "$A/stubs" --output "$A/dex"
"$BT/aapt2" compile --dir "$ROOT/res" -o "$A/res.zip"
"$BT/aapt2" link -o "$A/raw.apk" -I "$JAR" --manifest "$A/AndroidManifest.xml" -A "$A/assets" "$A/res.zip"
cp "$W/base/classes.dex" "$A/classes.dex"; cp "$A/dex/classes.dex" "$A/classes2.dex"
(cd "$A" && python3 - <<'PY'
import zipfile
from pathlib import Path
with zipfile.ZipFile("raw.apk", "a", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    for f in ["classes.dex", "classes2.dex", *sorted(Path("lib").rglob("*.so"))]:
        z.write(f)
PY
)
"$BT/zipalign" -f 4 "$A/raw.apk" "$A/aligned.apk"
# SIGNING_KEY is "password:base64 of the keystore", a secret of the repository. Without it a key made here signs, only for
# trying the app: Android does not install such a build over a release.
KEY=$W/local.keystore; export KEY_PASS=android
if [ -n "${SIGNING_KEY:-}" ]; then
  KEY=$A/release.keystore; KEY_PASS=${SIGNING_KEY%%:*}; (umask 077; base64 -d <<< "${SIGNING_KEY#*:}" > "$KEY")
elif [ ! -f "$KEY" ]; then
  keytool -genkeypair -keystore "$KEY" -storetype PKCS12 -storepass:env KEY_PASS -alias local -keyalg EC -groupname secp256r1 \
    -validity 18250 -dname "CN=Trinuki local build"
fi
"$BT/apksigner" sign --v4-signing-enabled false --ks "$KEY" --ks-pass env:KEY_PASS \
  --out "$OUT/Trinuki-arm64.apk" "$A/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT/Trinuki-arm64.apk" | head -2
echo "$VERSION" > "$OUT/version.txt"
ls -lh "$OUT"
