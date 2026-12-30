# Instructions for agents

## The wiki

The [wiki](https://github.com/natandiasm/trinuki/wiki) says which games were tried, on which version, and how fast they
ran. Its pages are the files of `wiki/`: edit them there, never on the site. A push to `main` publishes them
(`.github/workflows/wiki.yml`), and makes no release when nothing else but the wiki, a workflow, the README or this file changed.

### When to update it

Do this each time a problem report or a test of a game on a real phone comes in:

1. Take from the report: the game's name and ID, Trinuki's version, the resolution, the frame rate setting, and the
   `images/s` lines of `host.log` (the lowest, the middle one and the highest).
2. Compare with the newest row of the game's page made with the same resolution and frame rate setting.
3. **Better: update the wiki.** Better is a higher typical FPS, or the same one with a higher lowest, or a crash or missing
   objects gone. Add a row at the top of the game's table; keep the older ones.
4. **Not better: leave the wiki as it is**, and tell the maintainer what got worse and since which version.
5. **A game not there yet:** add its page whatever the result, with a line in `Games.md` and in `_Sidebar.md`.

With an update, bring these in line too: the status, "Last tested", the notes, and the game's line in `Games.md`.

### Status

- 🟢 **Stable**: playable, no crash in the last test, and full speed once the shaders of a place are ready.
- 🟠 **Unstable**: it can be played, but it slows down, misses objects or closes at times.

### Rules

- Only measured numbers, from a real phone. No estimates, and nothing from an emulator.
- Full speed is the game's own rate, not always 60.
- In English, short and not too technical.
- Never add a ROM, a save, a key, a picture of a commercial game, a report's contents, or who sent it.
- When what the engine does changes for the player, update `Ponpoko.md`.
