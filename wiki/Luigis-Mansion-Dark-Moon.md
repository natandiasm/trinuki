# Luigi's Mansion: Dark Moon

| | |
|---|---|
| Status | 🟠 **Unstable** |
| ID | `0004000000055F00` |
| Game's own rate | 30 FPS in the levels, more in some other parts |
| Last tested | v0.1.141 |

## Tests

| Version | Resolution | Frame rate | Lowest | Typical | Highest |
|---|---|---|---|---|---|
| v0.1.141 | 1× | Original | 33.3 | 39.5 | 47.1 |
| v0.1.122 | 1× | Original | 27.5 | 33.0 | 47.6 |
| v0.1.121 | 1× | Original | 24.4 | 32.8 | 49.6 |
| v0.1.119 | 1× | Original | 13.8 | 25.7 | 37.3 |
| v0.1.110 | 1× | Original | 13.7 | 24.6 | 44.3 |
| v0.1.106 | 1× | Original | 10.6 | 20.1 | 37.6 |
| v0.1.104 | 1× | Original | 9.0 | 20.4 | 31.4 |

## Notes

- Playable, and better with each version, but not yet at a steady 30.
- Since v0.1.141 it stays above 33 FPS (3 minutes of play); before, the heaviest places dropped to about 28. In new ones, objects may be missing for a moment, until their shaders are ready.
- The scenes are heavy: about a thousand draws for each picture.
- One test of v0.1.137 stopped showing pictures near its end. Since v0.1.139 a report notes what the game was doing when that happens.
- v0.1.122 closed by itself once, a few seconds after the game was opened. Opened again, it ran without a problem.
