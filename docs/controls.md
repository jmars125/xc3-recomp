# Controls

Input comes from the first SDL3 gamepad, the keyboard and the mouse, merged into one Switch controller (`runtime/input_win.c`). Buttons are ORed; each stick takes the source with the larger deflection. Keys and mouse buttons count only while the game window is in the foreground. `XC3_INPUT=none` disables both (automated runs). `XC3_*` settings can also be set in `xc3.ini` next to `xc3.exe` (`input = none`, `motion = 0`, `rumble = 0`); the environment overrides the file. `XC3_RUMBLE_STRENGTH` is the rumble strength in percent (0 to 300, default 130; 0 is the same as `rumble = 0`). `XC3_RUMBLE_CURVE` is the exponent applied to the amplitude before the strength (0.2 to 1.5, default 0.6; lower makes weak pulses stronger, 1 is linear). `XC3_RUMBLE_TRIGGERS=1` also drives the impulse triggers of an Xbox pad.

`XC3_PAD_LAYOUT` (`pad_layout`, the *Button layout* row on the Controls tab, live) picks which face button is Switch A:

- `nintendo`: by position, as on a Switch (the table below).
- `xbox`: south A, east B, west X, north Y, as an Xbox pad labels them; on a PlayStation pad cross is A, circle B, square X, triangle Y.
- `auto` (default): `nintendo` for every pad. XC3 lays out its art palette (and confirm and back in its menus) by where the Switch buttons sit, so a label mapping puts the arts on the wrong buttons.

Under `xbox`, `runtime/palette.c` redraws the game's button diamonds to match, as the archive is read (nothing is written to disk): the battle palette puts the talent art (A) at the bottom, B right, X left and Y top, with the same for the master arts on the left, the Interlink palette, the three-art palette (`menu/image/mnu414_cont06.wilay`) and the shortcut menu's button cross (`mnu501_cont01.wilay`). The battle HUD (`mnu417_cont01.wilay`, DLC 3's copy when it is installed) is read once, after the title screen, so a layout change moves the diamonds at the next start; the controls themselves change at once. The log names each file it moved (`palette: ... moved to the xbox layout`).

The log names the layout in effect (`input: gamepad layout ...`); the menu shows it under *Automatic*.

`XC3_PROMPTS` (`prompts`, the *Button prompts* row on the Controls tab, read at start) picks the glyphs the game draws for A, B, X and Y: `switch` (the game's own letters), `xbox`, `playstation`, or `auto` (default: PlayStation glyphs for a pad whose south button SDL reports labelled cross, Xbox letters for one labelled A, Switch letters otherwise). Each prompt shows the button that does the action under the layout in use: with `nintendo`, Switch X (north) shows as Y on an Xbox pad and as triangle on a PlayStation pad. `runtime/prompts.c` redraws the face-button cells of the game's two prompt atlases (`menu/image/icon_button.wilay` and `icon_button_y.wilay`) as the archive is read; nothing is written to disk. The log names the choice (`prompts: ... glyphs`).

| Switch | Gamepad (by position, Nintendo layout) | Keyboard and mouse | Action in the world |
|---|---|---|---|
| Left stick | left stick | W A S D | move |
| Right stick | right stick | mouse; arrow keys as a second source | camera |
| Y | west | left mouse button | attack |
| ZL | left trigger (over 50%) | right mouse button, Z | shield, lock on |
| ZR | right trigger (over 50%) | F, X | bow |
| X | north | Space | jump |
| B | south | Left Shift | run, cancel |
| A | east | E | interact, pick up |
| L | left shoulder | Q | abilities |
| R | right shoulder | R | throw weapon |
| Left stick click | left stick click | Left Ctrl | crouch |
| Right stick click | right stick click | C | first-person view |
| D-pad left, up, right, down | D-pad | 1 2 3 4 | quick-select |
| Plus | Start | Tab | menu, inventory |
| Minus | Back | M | map |

Esc is unbound in the game; it opens the settings menu and releases the mouse cursor (see Mouse camera). Z and X duplicate ZL and ZR so menu pages turn with two neighbouring keys; the menu tabs (L, R) are Q and R. The mouse wheel is unbound. The bindings are the tables of `input_map` in `runtime/input_map.c`: the keys (platform-neutral key ids) and one gamepad table per layout (gamepad inputs by position); `runtime/input_win.c` translates Win32 virtual keys and SDL buttons.

## Window keys

| Key | Gamepad | Action |
|---|---|---|
| F1 or Esc | Minus and Plus together | open or close the settings menu; the game gets no input while it is open |
| F10 | L3 + R3 (both stick clicks) | performance overlay: off, frame rate, full panel |
| F11 | | borderless fullscreen on or off, saved to `xc3.ini` |

The Minus+Plus combo never reaches the game. In the menu the arrow keys, the D-pad or the left stick move, Enter or A selects, Q and E or L and R switch tabs, Esc or B goes back (Switch button names, as in the table above).

## Remapping

The *Controls* tab of the settings menu lists, under the button layout, every Switch button and the eight stick directions the keys drive (movement and camera), each with two key cells and a controller cell. Select a cell, press A or Enter, then press the new key, mouse button or controller button; Esc or five seconds without a press cancel, and a controller button cancels a key cell. Delete, Backspace or X clears the selected cell. A key another action has moves to the new one (the description names the action it left); a controller button swaps with the one it replaces. A remapped controller button is physical: from then on the face buttons (A B X Y) stay where they are in both layouts, until the buttons are put back as the layout in use has them or *Reset all buttons* is chosen. F1, F8, F10, F11 and Esc cannot be bound (the menu, the flight recorder and the window keep them). Punctuation keys are named by their place on a US keyboard; the menu shows the character the keyboard layout in use puts there.

The tab writes `xc3.ini` lines, one per Switch button or stick direction: `bind_<button> = <entry>, <entry>, ...`. The button is `A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK`, or a stick direction `LSTICK_LEFT LSTICK_UP LSTICK_RIGHT LSTICK_DOWN` (movement, W A S D by default) and `RSTICK_...` (camera, the arrow keys). An entry is `pad:<name>` or `key:<name>`:

- pad names: `south east west north l r zl zr start back lstick rstick dpad_left dpad_up dpad_right dpad_down` (`zl`, `zr` are the triggers)
- key names: `a` to `z`, `0` to `9`, `f2` to `f7`, `f9`, `f12`, `num0` to `num9`, `space tab enter backspace lshift rshift lctrl rctrl lalt capslock insert delete home end pageup pagedown up down left right`, `num_add num_sub num_mul num_div num_decimal`, `minus equals lbracket rbracket semicolon apostrophe comma period slash backslash grave`, `mouse_l mouse_r mouse_m mouse_x1 mouse_x2`
- `key:default` and `pad:default` keep that part's defaults (`pad:default` is each layout's own button).
- `none` leaves the button unbound.

A line replaces every default of that button, pad and keyboard, so list the keys you still want or use `key:default`. Pad names are physical positions, so a line means the same in both layouts and replaces the layout's own button for that Switch button. Stick directions take keys only: the controller's sticks and the mouse camera always work. Buttons without a line keep the table above. Names are case-insensitive. An invalid entry logs one `input: bind ...` line and is skipped; a line without a valid entry changes nothing. The `XC3_BIND_<button>` environment variables work like any other setting. A changed line applies at once (`runtime/input_win.c` builds the tables again at its next poll).

A pad that reports its face buttons swapped (A/B and X/Y, as some GuliKit models do) is fixed with:

```
bind_A = pad:south, key:E
bind_B = pad:east, key:lshift
bind_X = pad:west, key:space
bind_Y = pad:north, key:mouse_l
```

## Mouse camera

Mouse motion (raw input) becomes right-stick deflection. Each presented frame takes the counts moved since the last frame, divides by the frame time and sets the deflection to `counts per second * XC3_MOUSE_SENS / 3000` of full, held for that frame, so the turn rate does not depend on the frame rate. This is not mouselook: the game's stick curve and dead zone still apply, so very slow movements do nothing and a fast flick saturates. The mouse deflection competes with the gamepad and arrow keys by the larger-deflection rule.

`XC3_MOUSE_SENS` (0 to 10, default 1; higher turns faster, 0 turns the mouse camera and the cursor capture off). While the window is the foreground window the cursor is hidden and confined to the client area. It is released on focus loss, minimise, while F11 changes the window, during a size or move loop and while a text entry is open. Esc releases it by hand: the cursor shows, the mouse camera and mouse buttons stop, and the window can be moved, minimised or closed. A mouse click inside the client area captures it again; that click does not reach the game. Activating the window by a click on its title bar or border does not capture, so it can be dragged or closed right away; Alt+Tab or a click in the client area captures as before. `XC3_INPUT=none` disables the capture too.

The stick direction bits (`StickLLeft` to `StickRDown`) are derived from the sticks at 50% deflection. A gamepad plugged in later is picked up within one second; with none connected the log says `input: no gamepad`.

## Scripted input

`XC3_INPUT_SCRIPT=<file>` replays presses. It is ORed with real input and still applies under `XC3_INPUT=none`. One event per line, `#` starts a comment:

```
<frame> <button> [hold_frames]            # A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK; hold defaults to 4
<frame> LSTICK|RSTICK <x> <y> [hold_frames]   # -32767..32767, up is +y
@<ms> <button> [hold_ms]                  # timed on the world clock
@<ms> LSTICK|RSTICK <x> <y> [hold_ms]
```

`<frame>` counts 60 Hz ticks of game time since the first frame (presented frames at 60 fps), so the title menus get the presses at the same game time at any frame limit. `@<ms>` counts milliseconds of the world clock: game time stepped since the end of the first save load (the player leaves the title screen's origin), so a timed event lands at the same game time at any frame rate and load length. A later load, such as fast travel, still shifts what follows. In a script with timed lines the untimed ones stop when the world clock starts, as the load ends at another tick in each run. Each event logs once (`input: script frame N tick T: A`). `tools/input/load_save.txt` loads the first save from the title screen: it presses A every 2.5 seconds until the world clock starts, so a cold start that shows the title late still loads. `tools/input/field_bench.txt` does the same and then walks and turns the camera for about three minutes, the input of the frame time measurements.

`XC3_INPUT_RECORD=<file>` (`input_record` in `xc3.ini`, or Input recording in the menu) writes the merged input in the same format, one line per button press and per stick segment: events before the world clock starts by tick, the rest timed; a button or stick held when the world clock starts is cut there and goes on as a timed event. The file replays as a script, which makes it the repro to attach to a bug report.

## Map-jump tour

A test tool that reaches the field of every region without anyone playing (`runtime/tour.c`, ported from Lucky7). `tools/tour_list.py` writes the destinations, every landmark's Skip Travel jump, from the extracted RomFS:

```
.venv-py314\Scripts\python tools\tour_list.py build\extracted\upd\romfs > build\upd\tour.txt
```

`XC3_TOUR=<list>` then jumps to each line in turn: it waits for the load (`XC3_TOUR_WAIT` seconds at least, default 25), saves `tour_<jump id>.png` in `XC3_TOUR_OUT` (default `tour`), turns the camera for 8 seconds and logs the frame rate of that turn (`tour: line N, jump J: F fps while turning`). The first jump waits `XC3_TOUR_START` seconds (default 60), until the world is shown and while no story event plays, so start from a save past the opening (`XC3_INPUT_SCRIPT=tools/input/load_save.txt`): during the opening's story chain the game ignores a jump, and a forced one crashed the renderer. `XC3_TOUR_FROM` and `XC3_TOUR_COUNT` pick lines. The game exits after the last one. After a jump the tour stops waiting for the field flag, which a jump to a shown field leaves clear, and goes by the load and `XC3_TOUR_WAIT` alone.

The tour records every pipeline and shader variant it meets in `pipeline-keys.bin` and `shader-answers.bin` next to the exe. `tools/pipeline_list.py merge --keys <pipeline-keys.bin>... --answers <shader-answers.bin>...` adds them to the lists the setup ships (`tools/data/pipeline-keys-xc3-2.2.1.bin.gz`, `tools/data/shader-variants-xc3-2.2.1.bin.gz`): `tools/prepare_shaders.py` translates the variants at install and appends the pipelines to the install's `pipeline-keys.bin`, which the boot prewarm builds, so a first visit meets its pipelines built. Neither list holds game code: a record is Vulkan state and shader hashes. Played installs merge the same way.

## Event Theater

`--event-theater <ID>` plays one Event Theater scenario and exits when its cutscene is over, with no controller, no title screen and no Event Theater menu (`runtime/event_theater.c`). It is a test tool for cutscenes: a scenario is a repeatable, short way to a given in-engine event, at any frame rate.

```
xc3 --event-theater 2          a scenario that is in-engine events only
xc3 --event-theater 4          a scenario that plays a prerendered movie, then an in-engine event
```

The ID is the scenario's ID in the game's `MNU_EventTheater_scn` table: 1 to 281 from the RomFS alone, 1 to 288 with the add-ons. `tools/event_theater_list.py` writes the list from the game's own files, one line per scenario with its title, whether it plays prerendered movies, and its events:

```
.venv-py314\Scripts\python tools\event_theater_list.py build\extracted\upd\romfs build\extracted\upd\aoc > build\upd\event_theater.txt
```

The output holds text from the game's tables, so it stays under `build\` and is not part of the repository.

A scenario plays its first event and every event that event's `linkID` chain leads to. An event is a prerendered movie when a movie file carries its name (`ev01005100` plays `movie/mv01005100.webm`); every other event is drawn in-engine. With the add-ons 8 of the 288 IDs are empty entries with no event, and `--event-theater` exits with code 1 on them. The Future Redeemed scenarios (IDs 400 on) are not reachable: the game reads them only in Future Redeemed mode.

The run needs no save and refuses a mode (`--selftest` and the like). The title's world loads as usual under the boot loading screen; then, in the title's update, the runtime makes the transition the title's menu makes when Event Theater is chosen, without opening the menu, and starts the scenario with the call the menu makes. While the title fades in and the scenario loads, the host presents are skipped until the scenario's event has begun and the game's loading screen is gone, so the display goes from the loading screen straight to the cutscene's first picture, a movie's as well as an in-engine event's. The hidden frames still end in the back end without a picture, so the game waits for the GPU as it does when they are shown. The run exits 0.25 s after the game's event flags clear, as a `--seconds` run exits (saves flushed, pipeline cache written), with code 0, or with code 1 when the scenario does not exist or never starts (`event theater: no scenario 999 (the main table has ids 1 to 288)`).

The tool reads the game's state through the object the real-time step keeps (patch set `realtime`, `XC3_REALTIME`, on by default): with that set off the run ends with code 1 after 5 minutes. The profile needs to hold a save: with none, the game stops at its first-boot autosave notice and the scenario never begins.

### Screenshots by the event clock

`XC3_SHOTS=e<lo>-<hi>:<step>` takes screenshots of an `--event-theater` run by the scenario's event clock (`event_theater.c` `event_theater_clock_us`), the way `XC3_SHOTS=w` takes them by the world clock, so runs at different frame rates are captured at the same moments of a cutscene. The clock is the game time the cutscene has been on screen, counted from the first present after its event began that finds the loading screen gone. Loads are left out, and so are the waits between the parts of a scenario: after 100 ms of game time with no event update and no movie frame the clock holds where the last one left it, until one comes again (each pause is logged, and the clock's final value too). Those waits last longer at 30 fps than uncapped, and longer when the data is not in the file cache. The shots go to `XC3_SHOTS_DIR` (default the current folder), 480x270 (`XC3_SHOTS_FULL=1` for the full size).

Shot `e<k>.png` is the first present at or after `lo + k * step` seconds, so the same name holds the same moment of the cutscene in runs at any frame rate, and each shot is logged with the clock value it was due at and the one it was taken at (`shot: e00012 due at 12.000 s of the event clock, taken at 12.033 s (present 1301)`). `XC3_SHOTS_NEAR=<s>[,<s>...]` adds shots those offsets before and after each step (`e<k>-m250.png`, `e<k>-p250.png`, in milliseconds; up to half the step), so a comparison between runs can measure how far apart an event lands. A run that takes shots by the clock also logs the frame times while the clock runs, leaving out the presents a shot was taken in and the frame that tears an event down, and the clock's value at the last present with activity.

The event clock counts the game's event updates, which a patch set (`evclock`, `recomp/patches-upd.txt`) makes visible; the run switches it on when `XC3_SHOTS` starts with `e` or `v`, or when `XC3_EVENT_LOG` is on, and it is off otherwise. The set only counts: the game's frame time for the event is the product it makes itself.

The options of this section act in `--event-theater` runs only. `XC3_EVENT_UPDATES` and `XC3_EVENT_COND` are the settings names of the `evclock` and `evcond` patch sets, not switches: outside an `--event-theater` run both sets stay off whatever the environment or `xc3.ini` says (the log notes that the setting was ignored), and inside one the run decides. `XC3_SHOTS=e` and `v` take no shots without `--event-theater`, and `XC3_EVENT_WEATHER` and `XC3_EVENT_CLOCK` are not read. `XC3_EVENT_LOG` is a diagnostic that also works in normal play ([event_theater.md](event_theater.md)).

`XC3_SHOTS=v<lo>-<hi>:<step>` takes the same shots (same names, `XC3_SHOTS_NEAR` the same) by the running event time instead of the clock (`event_theater.c` `event_theater_vtime_us`). The clock counts the game's steps, so across the parts of a chained scenario it drifts from the events' own time: an event that waits for a movie or a sound jumps ahead by 0.05 to 0.07 s when it goes on, and the step clock never counts the jump, so a 60 fps run reaches the same moment of a long scenario earlier on the clock than a 30 fps one. The running event time is, within a part, the event's own time (`event_log.c` `sync_step`, the frame block's time), plus the lengths of the parts before it (the last time each reached, added when the next event of the chain begins updating, found by `tracks_pass`); it stands still where the event time does (between parts, in a movie or a hold) and never goes back, so each due position is taken once. Each shot's log line gives the position it was due at and the one it was taken at, the part's number and event name, the event time inside the part and the clock: `shot: e00212 due at 212.000 s of the running event time, taken at 212.011 s (present 16472), part 2 ev06140100 event time 72.9 s, event clock 212.0 s`. The part's event time and its name come from the cutscene log's hooks, so `v` needs `XC3_EVENT_LOG=1` (without it no shots are taken, and the log says so). The run's end is logged with the running event time (`the running event time ends at`). A movie that plays without event time moving takes no shots while it plays.

### Weather and time of day

The Event Theater menu's Customize Scene screen offers a time (Morning, Afternoon, Evening, Night, Late Night, or Random; `fixed_time` in `MNU_EventTheater_scn` fixes it for 46 scenarios), a weather (Clear, Overcast, Rain and others, or Random), the equipment ("From latest save", "Original", "Customize"; `fixed_equip` fixes it for 24) and the subtitles. It passes the play call a block with the scenario, its first event, a weather, an hour and a minute and the party rows (`event_theater.c` explains it). `--event-theater` passes the first event's own weatherA, clockHour and clockMinute, the party rows zero (the party keeps its own look).

An event does not stop at the first event's weather. Before each event of a chain begins, the area's set-up (`area_setup`) applies the event's weather and time: its own keys when it has them, else one weather drawn from the event's list (`EVT_listEv` weatherA, weatherB: 19 events of 2.2.1 have two, in scenarios 21, 45, 50, 68, 70, 71, 76, 106, 119, 132, 168 and 275) with the game's own random number generator, an mt19937 seeded from the system tick. The draw differs from run to run at any frame rate, and the picture with it: scenario 68's events gave either a warm, sunlit look or a blue one with no sun shadow maps. The clock does not change in an event (`clockStop`, set in 678 of the 679 event rows): it is the block's, then each event's own (an event with no clock keeps the previous one's).

Two options pin them, for runs that must be compared:

```
XC3_EVENT_WEATHER=A | B | <weather id>
XC3_EVENT_CLOCK=<hh:mm>
```

`A` takes the first weather of each event's list (the lowest id: weatherA), `B` the second (A where the event has one), a number that id where the event's list holds it (A where it does not). The first event's block gets the row's A or B, or the number (weather 1 when the row has none). Events with no weather list keep the weather they inherit, which is then the pinned one. `XC3_EVENT_CLOCK` sets the block's clock and every event's clock after its own set-up. Both apply to `--event-theater` runs only: the patch set that carries them (`evcond`, two sites in `area_setup`) is off unless one of them is given, so without them the game's own instructions run at both sites and a player's game and story are unchanged. With `XC3_EVENT_LOG=1` the log has one `conditions` line per event set-up (`conditions ev04140100: weather 5 (draw 1 of 2), clock 08:00`: the weather in the world after the set-up, how it was chosen (`draw`, `option A of 2`, `option id 5, not offered: A`, `the event's keys`, `inherited`) and the clock) and a `clock` line when the clock changes minute.

## RenderDoc capture (blocked)

`XC3_RDOC=<frame>[,...]` (`runtime/rdoc_win.c`; `XC3_RDOC_DIR`, `XC3_RDOC_DLL`) loads RenderDoc before `vkCreateInstance`. RenderDoc hides `VK_EXT_external_memory_host`, which the back end requires for guest pool imports (`runtime/vk_memory.c`), so device creation fails under it. A capture needs a copy-based pool fallback first.
