# Ponpoko, the graphics engine

Ponpoko draws the 3DS's graphics on the phone's GPU. It is named after the sound of a tanuki drumming on its belly. It is
based on [picanative](https://github.com/zeranemesis/picanative), by zeranemesis, and changed a lot since.

## What it does

A game asks the 3DS's GPU to draw through lists of commands. Ponpoko reads these lists and asks the phone's GPU, through
Vulkan, for the same picture. The game's own code does not go through it: that part is already native.

## Shaders, and why a new place can stutter

Each material of a game needs a small program for the GPU, a *shader*, and the phone's driver takes time to make one. So
that the game does not stop for it:

1. **A general shader stands in** for the ones not ready, where it can. It is slower, but the object is seen at once.
2. **The right one is made in the background**, on the processor's slower cores, and replaces it.
3. **It is kept** for the next time, and those of earlier runs are made ready before the game starts.

Playing a place for the second time is therefore smoother than the first.

## More FPS than the game makes

With a frame rate above the game's own, Ponpoko makes pictures between the game's: it draws the scene again with objects
part of the way to their next position. The game's speed does not change.

| Frame rate | What it does |
|---|---|
| As the game | Only the game's own pictures. Each game has its own rate, often 30 or 60 |
| Always 60 FPS | Never goes lower. If it is too much for the phone, the game itself slows down |
| Up to 60, 90, 120 or 144 FPS | Goes lower when the phone does not keep up |
| Automatic | Starts at 60, and goes up or down with what the phone holds |

## Made for modest phones

- The game and its graphics are worked on by several cores at once.
- Vertices can be prepared by the processor or by the GPU, whichever suits.
- Textures stay compressed when the GPU can read them, which saves memory.
- Objects outside the picture are not drawn.
- What is kept in memory depends on how much the phone has.

It needs Vulkan 1.1. It is not made for one brand of GPU, but real tests so far were on an Adreno only; reports from
phones with a Mali are welcome.

## What is being worked on

- Making shaders faster while playing
- Making scenes with many objects cheaper
- Less work and memory for textures

For developers: the source and its layout are in
[`engine/`](https://github.com/natandiasm/trinuki/tree/main/engine).
