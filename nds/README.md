# Nintendo DS

A converter and an engine for Nintendo DS games, apart from the 3DS ones. **Experimental**, and not tried on many games yet.

In the app, a `.nds` game (or a `.zip` with one) is added, prepared and played like the others. Code met only while playing
runs too, slower; preparing the game again converts it, and compiles only what changed.

On a computer, from the command line:

- `dsrecomp game.nds -o game.so` turns a game's code into native code. It starts the game for some seconds to learn where its code is,
  writes it as C and compiles it with clang.
- `dsrun game.nds game.so` plays it with no window: it can press buttons (`--press`), save pictures (`--shot`), the sound (`--wave`) and the save (`--save`), and tell how fast it went.
  Without the second file, or with `--interpret`, it goes one instruction at a time. Both ways must give the same pictures.
- `dsrun` draws the 3D on the processor (`src/solid.cpp`). The app hands it to the graphics chip instead (`src/gpu.cpp`), and goes back to the processor if that fails.
- `dsrun --seen file` writes down code that was not converted; `dsrecomp --seen file` adds it.

```
cmake -S nds -B build-nds -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
ninja -C build-nds
```

## What works

Both processors, memory, timers, DMA, the cartridge, the 2D screens, the 3D part, sound, saves of any size, buttons, touch, microphone and clock.

Missing: the wireless. When a game shows its 3D on both screens by turns, it is sharper and has pictures in between by the graphics chip only.

Games for the DSi alone, from a cartridge or DSiWare, run in the DSi's own mode (`src/dsi.cpp`), those for both as on a DS. **Only test
programs were tried yet, no game.** It has the 16 MB of memory, the faster ARM9, the new shared memory, the new DMA, I2C, AES, the other touch
and sound chip, the microphone, the system's SHA-1 and RSA calls, and the console's disk (`src/nand.cpp`): made up each time, with the player's
settings, the game and its saves; only the saves are kept.

- The sound processor (`src/dsp.cpp`), by Teakra. It costs little while it waits, and a lot when a program keeps it busy all the time.
- The cameras (`src/camera.cpp`): on the phone, its own ones, asked for when a game looks through them.
- A memory card of 1 GB (`src/card.cpp`), one for all games: `dsi-card.img` in the app's folder, a disk image any computer can open.

Missing there: the Wi-Fi. A copy that is still encrypted is refused: no
key of a console is here.

## Where it comes from

Written from GBATEK and ARM's manuals, with three parts by others, under their own licenses:

- [`arm-recomp-core`](third_party/arm-recomp-core) (MIT): reads ARM instructions and writes them as C.
- [`freebios`](third_party/freebios) (BSD-2-Clause): a free replacement for the console's built-in functions.
- [`teakra`](third_party/teakra) (MIT): the DSi's sound processor, with some changes (its README says which).

The idea of rounding a game's models with PN triangles comes from [SM64DS DX](https://github.com/SM64DS-DX/sm64ds-dx) (MIT). The code here is our own.

No game, key or Nintendo file is here, and none is needed besides a copy of your own game.
