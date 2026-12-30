# Games

| Game | ID | Status | Typical FPS | Game's own rate | Last tested |
|---|---|---|---|---|---|
| [Kirby: Planet Robobot](Kirby-Planet-Robobot) | `0004000000183600` | 🟢 **Stable** | 51 (59–60 once shaders are ready) | 60 | v0.1.121 |
| [Luigi's Mansion: Dark Moon](Luigis-Mansion-Dark-Moon) | `0004000000055F00` | 🟠 **Unstable** | 33 (as low as 24) | 30 | v0.1.121 |
| [Mars3DS](Mars3DS) (homebrew) | `0004000000232100` | 🟢 **Stable** | 59 | 60 | v0.1.41 |
| [Super Mario 3D Land](Super-Mario-3D-Land) | `0004000000054000` | 🟢 **Stable** | 58 with "Always 60 FPS" | 30 | v0.1.121 |

## What the labels mean

- 🟢 **Stable**: playable, no crash in the last test, and full speed once the shaders of a place are ready.
- 🟠 **Unstable**: it can be played, but it slows down, misses objects or closes at times.

A label is about the last version tested, on the phone it was tested on. It is not a promise for every phone.

## How the numbers are read

- **FPS** are the new pictures shown each second, averaged over 10 seconds. "Typical" is the middle one of all these
  averages in a test; the lowest and the highest are on each game's page.
- **The game's own rate** is how many pictures a second the game itself makes in Trinuki. With "Frame rate: Original",
  that is the full speed. The other choices add pictures in between.
- **The first visit to a place is the slowest**, as its shaders are still being made. They are kept for the next time.
- Tests are played by hand, not always in the same place, so two versions are only roughly comparable.

So far everything was tested on one mid-range phone: Snapdragon 695 (Adreno 619), 8 GB of memory, Android 14.

## Add a game

1. Play for a few minutes, then open the game's page in the app: **More > Save problem report**.
2. [Open an issue](https://github.com/natandiasm/trinuki/issues) with that file, your phone's model, and how it went.

Never attach the game, its saves or keys.
