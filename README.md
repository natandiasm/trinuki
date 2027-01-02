<p align="center">
  <img src="docs/logo.svg" width="160" alt="Trinuki logo: a tanuki's face in an orange tile">
</p>

<h1 align="center">Trinuki</h1>

<p align="center"><b>Play your 3DS and DS games on Android as native apps.</b></p>

<p align="center">
  <a href="https://buymeacoffee.com/natandiasm"><img src="https://img.shields.io/badge/Buy%20me%20a%20coffee-support%20Trinuki-FFDD00?logo=buymeacoffee&logoColor=black" alt="Buy me a coffee"></a>
  <a href="../../releases/latest"><img src="https://img.shields.io/github/v/release/natandiasm/trinuki?label=download" alt="Download the latest release"></a>
</p>

Trinuki is an unofficial Android port of [ctrnative](https://github.com/zeranemesis/ctrnative), by zeranemesis. Add a
game you own, and your phone converts it into native code and runs it. It is not an emulator, and you don't need a PC.

ctrnative does the hard part: it is the project that turns 3DS games into native programs. Trinuki brings the whole
process to the phone, with a menu, touch controls and controller support. Nintendo DS games have [a converter and an
engine of their own](nds/README.md), made for Trinuki.

> **Experimental.** Expect bugs, and not every game works. DS games are the newest part, and the least tested.
> The [wiki](https://github.com/natandiasm/trinuki/wiki) lists the games tried and how they ran. You can
> [add your test](https://github.com/natandiasm/trinuki/wiki/Contributing) too.

## Screenshots

![The menu of Trinuki: a grid of tiles for your games, with a button to add one](docs/menu.png)

<details>
<summary>More screenshots</summary>

<p>
  <img src="docs/game-page.png" width="32%" alt="The page of a game, with Start, Saves and Settings">
  <img src="docs/mars3ds-title.png" width="32%" alt="Title screen of the example game">
  <img src="docs/mars3ds-play.png" width="32%" alt="The example game being played">
</p>

</details>

<sub>Trinuki is made for the games you own. The one pictured,
[Mars3DS](https://github.com/BotRandomness/Mars3DS), is only an example, chosen because it is open source.</sub>

## Features

- **Everything on the phone.** Add a ROM, wait while it is converted, play. Each game is converted only once.
- **A menu like the 3DS's.** Each game has a tag with its console (DS or 3DS), and has its own page to start it, manage its saves (export, import, delete) and change
  its settings. You can also put a game on the phone's home screen.
- **Cloud save.** Connect your own Dropbox, and every game's saves are backed up there, to continue on another phone
  ([how it works](#cloud-save)).
- **Touch controls**, hidden while a controller is connected. Move them anywhere on the screen, change their size and visibility, or hide them with one tap. The bottom screen is touched directly.
- **A menu over the game**, with Android's Back button: resolution, frame rate, screen layout, filters and touch controls change while you play.
- **Controllers** over Bluetooth or USB, detected and mapped on their own. Any button can be changed in Settings.
- **Smoother motion.** Aims for 60 FPS, or more if the phone and its display can. The game's own speed never changes, and
  "As the game" turns this off.
- **Screen layouts:** like a 3DS, side by side, large top screen, top screen only, or your own.
- **Ponpoko, its own graphics engine.** Draws the 3DS's graphics on the phone's GPU, keeping what it learns about each game so
  that it runs smoother the next time. It is based on picanative.
- **Nintendo DS games (experimental).** Both screens, 3D, sound, touch and saves. Their 3D is drawn by the phone's GPU (OpenGL ES 3), or by the processor where that fails, at up to
  4× the resolution, with smooth textures and edges, less flicker far away, and in a 16:9 view that shows more of the world at the sides. Frames in between the game's own can bring it to 60 or 120 FPS, also when the 3D is on both screens. An option rounds the corners of characters and objects, in games that light them in 3D. 2D stays sharp at any screen size (Pixel AA). Games can hear the microphone, and DSi games can see through the cameras and use a memory card. No wireless, and most graphics settings are for 3DS games only.
- **Graphics settings:** internal resolution, anti-aliasing, FPS counter and more, for all games or for just one.

## Requirements

| | |
|---|---|
| Android | 10 or later |
| Processor | 64-bit ARM. Older ones (Cortex-A53, A72, A73) should work, but are [not tested on a phone](#older-processors) |
| Graphics | Vulkan 1.1 |
| Storage | about 1 GB, plus the game |
| Game | dumped from your own console: `.3ds`, `.cci`, `.cia`, `.cxi`, `.app` or `.3dsx`; `.nds` for DS ([more](#game-files)) |

More memory makes converting a game faster. A phone short of it compiles one file at a time.

### Game files

Add cartridge dumps, installable games and homebrew just as they are, also when compressed by Azahar or inside a `.zip`;
`.7z` and `.rar` have to be extracted first. Trinuki comes with no keys: if your game is encrypted, the app asks for the
keys file of your own console (`aes_keys.txt`, and `seeddb.bin` for some games) and keeps it on your phone only. Updates
and DLC are not supported.

DS games are `.nds` files, also inside a `.zip`; DSiWare may be a `.cia` too. Those with DSi extras run as on a DS. Games for the DSi alone, cartridges and
DSiWare, are new and only tried with test programs so far; they need a decrypted copy, as Trinuki has no DSi keys.

## Installing

1. Download the APK from the [latest release](../../releases/latest) and install it.
2. Open Trinuki, tap **Add** and choose your game.
3. Wait for it to be converted, then tap **Start**.

## Cloud save

It is optional, and off until you connect an account: tap the cloud in the main menu, then **Connect Dropbox**.

- **When:** saves are sent once you connect and each time you leave a game. Before a game starts, Trinuki brings newer
  saves from the cloud. If you played on two devices, it asks which saves to keep. Replaced saves are kept as a backup on
  the phone.
- **What is sent:** each game's saves and extra data, with its title, in a `.zip` of up to 150 MB. Never ROMs or keys,
  nor what a game writes to the virtual SD card.
- **Where:** straight from your phone to your Dropbox. Trinuki has no server of its own.
- **What Trinuki can access:** only its own folder there (`Apps/Trinuki`), not your other files. It also reads your
  name, email and free space, to show them on the Cloud save page. Your password is typed on Dropbox's site, never in the app.
- **To stop:** tap **Disconnect** on the same page. The saves already sent stay in your Dropbox until you delete them.

## How it works

1. **Translate.** The game's code, made for the console's processor, is turned into C.
2. **Compile.** A compiler running on the phone turns that C into a native ARM64 library.
3. **Shaders** (3DS only). The game's graphics programs are translated ahead of time when possible, otherwise while playing.
4. **Run.** The engine loads the library and the game runs as native code.
5. **Learn.** If a game reaches code that was not translated yet, only what changed is rebuilt. A DS game keeps running
   meanwhile, slower there, and is rebuilt by itself once you leave it.

## Technical details

| Library in the APK | What it is |
|---|---|
| `libpicanative_engine.so` | Ponpoko, the graphics engine, built from `engine/` |
| `libmain.so` | the host, built from ctrnative's source plus `patches/` (a crash at startup, frame rate, known pipelines, controllers, fast cores) |
| `libSDL3.so` | SDL, the official APK's |
| `lib3dsrecomp.so` | [3dsrecomp](https://github.com/zeranemesis/3dsrecomp), branch `multi-jeux` plus `patches/`, built for ARM64 |
| `libdsrecomp.so`, `libtrinuki_ds.so` | the Nintendo DS converter and engine, built from `nds/` |
| `libclang.so`, `liblld.so`, `libzig.so` | clang and lld 21, as bundled in Zig 0.16, called through `native/launcher.c` |
| `libpython.so` | CPython 3.14 for Android (Chaquopy) |
| `libpn_shaders.so` | shader translator that calls the one already inside the engine |
| `libpreparation.so` | a tar.gz: ctrnative's scripts, Python's library, NDK r29 headers, a system font |

- Graphics engine: Ponpoko (`engine/`) is [picanative](https://github.com/zeranemesis/picanative)'s published source (MIT, by
  zeranemesis) with our changes. It keeps the library name and the interface that ctrnative expects.
  `ENGINE=official ./build.sh` puts the official APK's engine in instead, to compare.
- Package: `io.github.natandiasm.trinuki`; it installs beside the official app instead of replacing it.
- Games, saves and logs: `Android/data/io.github.natandiasm.trinuki/files` (`host.log`, and `host.log.1` for the previous run).
- A game stopped? On its page, **More > Save problem report** makes a zip to attach to an issue: logs and phone details, no
  ROM or saves.
  Uninstalling the app deletes them.

### Older processors

The app has no instruction past ARMv8.0
without a check of the processor first. On an emulated Cortex-A53 (`qemu-aarch64`, no graphics), the whole conversion of
a game ran, then the host and the converted game, the engine being a stand-in; the real one started there, up to the
search for a graphics driver. Drawing, and the speed, are not tested on such a phone yet.

### New Nintendo 3DS games

Games made only for the New 3DS get its memory, C-stick, ZL and ZR (`patches/ctrnative-new-3ds.patch`), on the touch
controls too. Tested with a small program of our own, not with a commercial game. Games for both consoles run as on the
old one.

## Building

`./build.sh` on Linux x86-64; the requirements are listed at the top of the script. Every download has a pinned
SHA-256. The APK is written to `out/`. A local build is signed with a key made on
your computer, so it does not install over a release.

GitHub Actions builds the APK on every push; a push to `main` also publishes it as a release, signed with a key kept in
the repository's secrets.

## Use of AI

This project is developed with AI as a tool (Claude, through Claude Code), which is credited as co-author in the
commits. I am a developer, and I review the changes before publishing them.

## Support

Trinuki is free and made in spare time. If it is useful to you, you can [buy me a coffee](https://buymeacoffee.com/natandiasm)
or give the repository a star. Both help it keep going, and neither is needed to use it.

## Credits

- [ctrnative](https://github.com/zeranemesis/ctrnative), [picanative](https://github.com/zeranemesis/picanative) (which
  Ponpoko is based on) and
  [3dsrecomp](https://github.com/zeranemesis/3dsrecomp), by zeranemesis (MIT). Trinuki is not affiliated with or endorsed
  by their author.
- The APK also carries [Zig](https://ziglang.org) (MIT) with LLVM's clang and lld (Apache 2.0 with LLVM exceptions),
  [CPython](https://www.python.org) (PSF License), as built by Chaquopy (MIT), [SDL](https://libsdl.org) (zlib),
  [Dawn](https://dawn.googlesource.com/dawn) (BSD 3-Clause), headers of the Android NDK, and the font Noto Sans JP (SIL
  Open Font License 1.1).
- [Pocket Native](https://github.com/whovian64/pocket-native), by whovian64 and contributors (MIT): the ideas of running
  the games' vertex programs on the processor, many vertices at a time, of keeping
  textures compressed for the GPU, and what earlier draws came to.
- For DS games, [arm-recomp-core](nds/third_party/arm-recomp-core) (MIT) and [FreeBIOS](nds/third_party/freebios) (BSD
  2-Clause).
- [Mars3DS](https://github.com/BotRandomness/Mars3DS), by BotRandomness (MIT), in the screenshots.

The app lists all of these, with the full text of each license, in Help → Licenses and credits.

## License and legal

Trinuki is under the [MIT License](LICENSE).

Not affiliated with Nintendo; "Nintendo 3DS" is a trademark of Nintendo. No game, key or Nintendo asset is included. Use
only games you own. Do not add ROMs, or anything generated from them, to this repository or its issues.
