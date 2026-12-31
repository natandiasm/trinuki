# A DS game prepared on the device: its code converted (nds/), compiled and linked. Run by the menu as the engine's own
# script for 3DS games is (prepare.sh): L the app's programs, I its own folder, G the game's, N the game's name.
set -e -o pipefail
umask 007
P=$I/prep X=$I/prep/tx/usr
S=$(stat -c '%s %Y' $L/libpreparation.so)
if [ "$(cat $P/stamp 2>/dev/null)" != "$S" ]; then # the same tools, unpacked the same way: whichever comes first
  echo "[prep] the tools unpacked (once per version of the app)"
  rm -rf $P; mkdir -p $P/tmp $P/bin; tar xzf $L/libpreparation.so -C $P
  mkdir -p $P/py/bin; ln -s $L/liblld.so $P/bin/ld.lld; ln -s $L/libpython.so $P/py/bin/python3
  echo "$S" > $P/stamp
fi
export HOME=$P TMPDIR=$P/tmp
D=$I/ds/$N; mkdir -p $D
T="--target=aarch64-linux-android29"
$L/libdsrecomp.so "$G/rom.nds" -o $D/game.so --seen "$G/seen.ds" --keep $D/kept --include $P/ds --cc $L/libclang.so \
  --cflags "$T -resource-dir $X/lib/clang/21 --sysroot=$P/tx -O1" \
  --ldflags "$T --ld-path=$P/bin/ld.lld -nostdlib -Wl,-z,max-page-size=16384 $X/lib/crtbegin_so.o $X/lib/clang/21/lib/linux/libclang_rt.builtins-aarch64-android.a $L/libtrinuki_ds.so /system/lib64/libc.so /system/lib64/libm.so /system/lib64/libdl.so $X/lib/crtend_so.o"
cp $D/game.so "$G/lib${N}_aot.so.part"; mv "$G/lib${N}_aot.so.part" "$G/lib${N}_aot.so"; rm $D/game.so
echo "[prep] ready: $G/lib${N}_aot.so"
