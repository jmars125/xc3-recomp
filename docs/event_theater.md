# Event Theater test tools

Tools for looking at the game's cutscenes without playing to them. [controls.md](controls.md), "Event Theater", describes
`--event-theater <ID>`, the screenshots by the event clock and the pinned weather and time of day; this page describes the
cutscene log and what the tools cannot do.

The scenario IDs are those of the game's `MNU_EventTheater_scn` table. Their titles are text from the game's tables, so
this page does not list them: `tools/event_theater_list.py` prints them, with each scenario's events and whether it
plays prerendered movies, from the game's own extracted files (`build\` holds the output; nothing of it is committed).

## The cutscene log

`XC3_EVENT_LOG=1` (patch set `evlog`, `runtime/event_log.c`) is a diagnostic: it is off by default, it works in normal play as well as under `--event-theater` (the clock in front of each line is -1 outside it), and it is not needed to play. It writes one `evlog` line per thing an
in-engine event does, with the `--event-theater` event clock and the event's own time in front (the clock is -1 outside
`--event-theater`, and the clock runs only while the patch set `evclock` is on, which `XC3_EVENT_LOG` switches on):

```
[host] evlog   11.4999   11.5000 camera #33 shot 5 at (15.40 -6.01 41.90)
[host] evlog   11.7999   11.8000 sound post ev01108100_0010 (object 0xa2cc3bf8)
[host] evlog   11.7999   11.8000 subtitle 1: <the line's text>
[host] evlog   11.8332   11.8334 motion 0x34d369810 layer 6 weight 1.00 (0x1 0x1)
[host] evlog   16.3332   16.3334 camera #33 shot 6 at (11.90 -6.48 40.71)
```

Each event of a scenario's chain is logged when it starts (`event <obj> begin <name>, tracks <n>`, then one `track`
line per track with its type, the vtable as a main offset, and its name where the event data carries one) and when it
stops updating. The names come from the event's data: the data root `[[event+0xc8]+0x10]` holds at +0x30 a vector of
every track's data element (its id at +0x10 matches the track's +0x50), and per track type a vector of its own (+0x110
the actors, +0xd0 the effects); an actor's name is inline at its element's +0x64, the event's own name inline in another
element. The `end` line is the log's own detector, not an event of the game: an event whose tracks have not been passed
for 120 track passes (one pass per event update of any event). The title's own event, which `--event-theater` ends
before the clock starts, is logged `begin` at -1 and `end` 119 frames into the clock. The other lines:

| line | what it is | where it comes from |
|---|---|---|
| `segment begin <frame> len <n>` / `segment end` | the player follows a synced stretch | `event_sync_step` (main+0x338234), player +0x158/+0x15c |
| `jump +<s>` / `jumps: <n> more` | the event's time moved more than 1.5 steps in one update; later ones within 0.5 s counted | the same |
| `hold since <clock>` / `hold ends after <s>` | the event's time stood still for more than 0.25 s | the same |
| `pace wall <s> (clock <s>, ahead <s>)` | every 2 s of the event clock: the wall time since the clock started against the clock; `ahead` grows by a stall of the game thread (the clock counts the steps the game took) | the same |
| `camera #<i> shot <n> at (x y z)` | a camera track cuts to its next shot | track type main+0x1ab2f28: shot at +0x17c, position at +0x60 |
| `clip begin/end #<i> id <id> frames <a>-<b>` | an effect track's active entry | track type main+0x1ab35b8, +0x88 (count at +0x288) |
| `sound post <name>` | Wwise `PostEvent` by name: the event's cues (`ev01108100_0010`), props' loops, ambience | the game's call at main+0x6240c of main+0x113d110 |
| `sound prepare <name>` | a cue prepared a few seconds ahead of its post | main+0x63398, main+0x113d5f0 |
| `line end <name>` | the event's sound track ends a voiced line (the speaker's talk layer stops right after) | track type main+0x1ab3138, main+0x3bd994 |
| `subtitle <id>: <text>` | a line of the event's text shown | main+0x3f5564, its lookup main+0xd11ec8 at main+0x3f5604 |
| `motion [<name>] <obj> layer <l> weight <w> ... from main+<caller>` | a character's motion layer set, logged when its weight or arguments change: layer 6 is the talking animation (on at a line's post, off after its end), 0 the body | main+0xb00768, hooked at main+0xb00770 |
| `character <obj> is <name>` | the actor a character belongs to, from an event actor handle (vtable main+0x1ab2a90; its +8 is the actor's object, the name at +0xf8) in the caller's registers | the same |
| `<label> #<i> key frame <f>` / `<label> #<i> flag <v>` | one field followed per track type (`event_log.c` `watched`): the active key's first frame of the render overrides (main+0x1ab37c8 +0x64, main+0x1ab3878 +0x124, main+0x1ab39d8 +0x2a4, which call `render_override_owner` and switch together), the world state track (main+0x1ab3718 +0x60), the map objects track (main+0x1ab3298 +0x6a0) and type main+0x1ab3088 (+0x98); a flag of types main+0x1ab3388 (+0x254) and main+0x1ab3438 (+0x54) that pulses | the track pass |
| `actor action handle <h>` | an event actor action | main+0x4189e0, hooked at main+0x4189e8 |
| `movie key <i> '<name>' ... state <a> -> <b>` | a movie track found its key; state 1 is opened, 3 played | main+0x3d1e38, its call of main+0x3d1f08 at main+0x3d1f00 |
| `movie key check` / `movie not loaded` | while a key waits (state 1), at most every 0.5 s: the track's entries, the manager's loaded test, the video thread's queued frames and pause flag | the same |
| `movie track <t> '<name>' entries <a> -> <b>` | the movie track's lookahead added or pruned entries, with its window | main+0x3d1518, its prune calls at main+0x3d166c and main+0x3d169c |

The hooks replace one instruction each (`evlog` sites in `recomp/patches-upd.txt`): either a call, which `event_log.c`
makes itself around its logging, or an instruction just after a function has saved its return address, which it
performs. With `XC3_EVENT_LOG` unset the sites run the game's own instructions. A character is named once one of its
motion calls comes from the event's actor code with an actor handle in its registers; most are named within the first
seconds, a few never are. The speaker of a subtitle is the character whose layer 6 turns on right after it. The movie
track (main+0x1ab3928) shows in the `movie` lines. Track types not yet followed: main+0x1ab2e78, main+0x1ab34e8 and
main+0x1ab3668 (no field of their first 0x800 bytes changed over 40 s of one scenario).

The log reads the event's data through pointers inside it, and a stale one can name a page the game gave back. Every read
of guest memory in `event_log.c` therefore goes through `plat_mem_readable` and copies its window first; an unreadable
range reads as zeros, and the first 16 are logged with their address and length (`evlog: unreadable guest memory`).

Two runs of a scenario at different frame rates can be lined up entry by entry, which shows the first thing that
happened at a different time.

## Limits

- The tools run on the game as it is: `--event-theater` holds the game at 30 fps while an event plays (`XC3_CUTSCENE_30`,
  on by default). With `XC3_CUTSCENE_30=0` some events do not end above 30 fps, and a run that never reaches the
  end has to be stopped from outside; the exit code 1 paths only cover a scenario that does not exist or does not begin.
- The tools read the world's state through the object the real-time step stores (patch set `realtime`): with it off the
  run exits with code 1 after 5 minutes.
- The Future Redeemed scenarios (IDs 400 on) are not reachable: the game reads them only in Future Redeemed mode, which
  the title does not enter.
- The profile has to hold a save: with none the game stops at its first-boot autosave notice and the scenario never begins.
