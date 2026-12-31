# Nintendo DS

A converter and an engine for Nintendo DS games, apart from the 3DS ones. **It is not in the app yet**: it runs on a
computer, from the command line.

- `dsrecomp game.nds -o game.so` turns a game's code into native code. It starts the game for some seconds to learn where its code is,
  writes it as C and compiles it with clang.
- `dsrun game.nds game.so` plays it with no window: it can press buttons (`--press`), save pictures (`--shot`) and tell how fast it went.
  Without the second file, or with `--interpret`, it goes one instruction at a time. Both ways must give the same pictures.
- `dsrun --seen file` writes down code that was not converted; `dsrecomp --seen file` adds it.

```
cmake -S nds -B build-nds -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
ninja -C build-nds
```

## What works

Both processors, memory, timers, DMA, the cartridge, the 2D screens, the 3D part, buttons, touch and clock.

Missing: sound, saves written to disk, saves of a size other than 8 KB, the wireless, the microphone, mosaic, the large bitmap background, a picture
behind the 3D, smoothed edges, and joining the app.

## Where it comes from

Written from GBATEK and ARM's manuals, with two parts by others, under their own licenses:

- [`arm-recomp-core`](third_party/arm-recomp-core) (MIT): reads ARM instructions and writes them as C.
- [`freebios`](third_party/freebios) (BSD-2-Clause): a free replacement for the console's built-in functions.

No game, key or Nintendo file is here, and none is needed besides a copy of your own game.
