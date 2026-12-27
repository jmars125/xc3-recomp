# Camera-flight benchmark

`tools/flight_bench.py` flies the game's camera along five fixed routes over landmarks, one per region (Aetia, Fornis, Keves, Pentelas, Cadensia), and reports the frame times. Each flight is a game of its own: it starts from the title with an empty profile and no save, loads the field, puts a party and the world's monsters and NPCs in it, waits for the area to load and then flies. Nobody has to play, and your saves are not touched.

It needs game version 2.2.1 and a finished build ([building.md](building.md)).

## Running it

Write the landmark catalog once. It is game data, so it stays under `build/`:

```
.venv-py314\Scripts\python tools\tour_list.py build\extracted\upd\romfs --catalog build\upd\landmarks.txt
```

Then fly, change something, fly again and compare:

```
python tools\flight_bench.py --name before --repeat 3
python tools\flight_bench.py --name after --repeat 3
python tools\flight_bench.py --compare before after
```

The flights take about 6.5 minutes a pass, plus the loads. `--only keves` flies one route (29 s), `--exe` names another build, and `--dry-run` only writes the flights. Close other programs and leave the game's window in front.

Results are in `build/flight-bench/<name>/`: `results.txt` (the table), `results.json`, the flights and each run's log. The same `--name` again adds runs, as long as the machine, the exe and the settings are the same. A route's numbers are the medians of its runs. A run whose field never came up, whose flight started before the field was up or whose flight was cut short does not count, and the exit code is then 1. Notes below the table, and below a comparison for both sides, name what makes a number doubtful: a rate near the frame limit, an area that still loaded, a party left behind.

## What is measured

Only the flight itself: mean fps, the 50th, 95th and 99th percentile and the longest frame time, the frames over 100 ms, the pipelines built during the flight and those a frame waited for, and the characters updating (median/most). Percentiles are rounded up to 0.25 ms.

The camera follows the game's clock, so every run shows the same places at the same times at any frame rate. The settings that matter are pinned at the top of the script (`SETTINGS`): fullscreen at 1920x1080, bilinear upscaling, no frame generation, clear weather.

## Limits

- The game's highest frame limit is 360 fps. A route that averages above 90 % of it gets a note: its fast frames are held back.
- A compositor or driver may cap the frame rate as well. Suspiciously round results, such as 60, usually mean that.
- Keys of `xc3.ini` the script does not pin apply. `XC3_*` variables of the shell are passed on and recorded, and `--compare` lists those that differ; a change in `xc3.ini` is not recorded.
- The first run after a driver or shader cache change builds pipelines the later ones find ready.
- Monsters and NPCs act on their own, so single frames differ between runs. Use `--repeat`.

## The options behind it

All are off by default and work without the script. An invalid `--field-at`, party, flag, flight or hold value stops the game before it starts.

| Option | Effect |
|---|---|
| `--field-at <jump id>`, `XC3_FIELD_AT` | Loads the field at that jump from the title. `XC3_TOUR` names the list the id is looked up in ([controls.md](controls.md), "Map-jump tour"). The game writes no save in such a run. |
| `XC3_FIELD_PARTY=<id>,...` | The party of a field start, up to 7 character ids; the first is the leader. |
| `XC3_FIELD_FLAGS=populated` | Late story progress for a field start, which puts the NPCs in place. |
| `XC3_FIELD_WEATHER=<id>` | Keeps a field start at one weather; the game draws it at random. |
| `XC3_CAM_FILE=<file>` | Flies the camera: a line `@<ms> x y z yaw pitch` holds a pose from that time on, `@<ms>~ ...` is a keyframe of a smooth curve. Metres and degrees, y up, yaw 0 along +z. |
| `XC3_PLAYER_HOLD=camera[,<back>[,<down>]]` | Takes the party along with the flight, that many metres behind and below the camera. Monsters and NPCs appear around the party. |
| `XC3_WORLD_LOG=1` | Logs once a second how many characters updated. |
| `XC3_SETTLE=<quiet ms>,<cap ms>` | Holds the flight at its first keyframe until the field is up and nothing has loaded for the quiet time, at most for the cap. Both count from when the field is up. |
| `XC3_FT_WINDOW=<lo>-<hi>` | Logs the frame times between two times of the flight in ms. |

The patch sets `camtool` and `playerlog` (`recomp/patches-upd.txt`) go on with the options that need them. Their own switches, `XC3_CAMTOOL` and `XC3_PLAYERLOG`, which every set has, do nothing.
